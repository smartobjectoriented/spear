/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Operator-only control for the configured inference service.
 *
 * The service is found, proven to be ours, stopped and started on the
 * training host through fixed scripts run over SSH. Nothing here accepts a
 * PID or a shell fragment from the command line.
 */

#ifndef MODELS_INFERENCE_SERVICE_H
#define MODELS_INFERENCE_SERVICE_H

#include <common/sp.h>

struct training_execution_configuration;
struct training_launcher_command_runner;

/**
 * @brief The inference service cannot be controlled safely.
 *
 * Derives from RuntimeError.
 */

SP_EXC_DECLARE(InferenceServiceError);

/**
 * @brief Where the inference service is in its life cycle.
 */

enum inference_service_status {
	INFERENCE_SERVICE_STATUS_RUNNING,  /**< "RUNNING" */
	INFERENCE_SERVICE_STATUS_STOPPED,  /**< "STOPPED" */
	INFERENCE_SERVICE_STATUS_STARTING, /**< "STARTING" */
	INFERENCE_SERVICE_STATUS_STOPPING, /**< "STOPPING" */
	INFERENCE_SERVICE_STATUS_UNKNOWN,  /**< "UNKNOWN" */
};

/**
 * @brief The text value of a service status.
 *
 * @param status  The status.
 * @return The value, e.g. "RUNNING".
 */

const char *inference_service_status_str(enum inference_service_status status);

/**
 * @brief Who is using the GPU the training run wants.
 */

enum gpu_workload_owner {
	GPU_WORKLOAD_OWNER_AVAILABLE,                 /**< "AVAILABLE" */
	GPU_WORKLOAD_OWNER_BUSY_BY_MANAGED_INFERENCE, /**< "BUSY_BY_MANAGED_INFERENCE" */
	GPU_WORKLOAD_OWNER_BUSY_BY_OTHER_WORKLOAD,    /**< "BUSY_BY_OTHER_WORKLOAD" */
	GPU_WORKLOAD_OWNER_BUSY_UNKNOWN,              /**< "BUSY_UNKNOWN" */
};

/**
 * @brief The text value of a GPU owner.
 *
 * @param owner  The owner.
 * @return The value, e.g. "AVAILABLE".
 */

const char *gpu_workload_owner_str(enum gpu_workload_owner owner);

/**
 * @brief What one look at, or one action on, the inference service found.
 */

struct inference_service_result {
	const char *status;        /**< A service status value, or whatever the host said. */
	const char *health;        /**< "READY", "NOT_READY" or "UNKNOWN". */
	bool identity_verified;    /**< The process was proven to be the configured service. */
	const char *process_group; /**< Its process group id as text, or NULL. */
	const char *detail;        /**< Free-form explanation; "" when none. */
};

/**
 * @brief Builds a result.
 *
 * @param status             Service status value.
 * @param health             Health value.
 * @param identity_verified  Whether the process was proven to be ours.
 * @param process_group      Process group id as text, or NULL.
 * @param detail             Explanation; NULL is stored as "".
 * @return The result.
 */

struct inference_service_result *inference_service_result_new(const char *status,
							       const char *health,
							       bool identity_verified,
							       const char *process_group,
							       const char *detail);

/**
 * @brief Anything that can report on, stop and start the inference service.
 *
 * Filled by the controllers of this module and by doubles; call it through
 * the inference_service_controller_ functions below. Every entry returns a
 * result, or NULL with a pending error.
 */

struct inference_service_controller {
	void *self; /**< The object behind; first argument of every entry. */

	/** Who holds the GPU, when the controller knows; NULL when it does not say. */

	const enum gpu_workload_owner *owner;

	struct inference_service_result *(*status)(void *self);
	struct inference_service_result *(*stop)(void *self);
	struct inference_service_result *(*start)(void *self);
	struct inference_service_result *(*wait_stopped)(void *self);
	struct inference_service_result *(*wait_ready)(void *self);
};

/**
 * @brief Reports the state of the service.
 *
 * @param self  The controller.
 * @return The result; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_status(struct inference_service_controller *self);

/**
 * @brief Stops the service and waits for it to be gone.
 *
 * @param self  The controller.
 * @return The state after the stop; NULL with a pending error.
 * @exception InferenceServiceError when the stop is refused or fails.
 */

struct inference_service_result *
inference_service_controller_stop(struct inference_service_controller *self);

/**
 * @brief Starts the service and waits for it to be ready.
 *
 * @param self  The controller.
 * @return The state after the start; NULL with a pending error.
 * @exception InferenceServiceError when the start fails.
 */

struct inference_service_result *
inference_service_controller_start(struct inference_service_controller *self);

/**
 * @brief Waits until the service is stopped, within the controller's bound.
 *
 * @param self  The controller.
 * @return The last state seen; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_wait_stopped(struct inference_service_controller *self);

/**
 * @brief Waits until the service answers its health check, within the
 *        controller's bound.
 *
 * @param self  The controller.
 * @return The last state seen; NULL with a pending error.
 * @exception Whatever the controller raises.
 */

struct inference_service_result *
inference_service_controller_wait_ready(struct inference_service_controller *self);

/**
 * @brief Fixed-command controller over SSH; never takes a PID or a shell
 *        from the command line.
 */

struct ssh_inference_service_controller {
	const struct training_execution_configuration *configuration;
	struct training_launcher_command_runner *runner;
};

/**
 * @brief Builds the SSH controller of the configured service.
 *
 * Only a wrapper the harness itself declared may be controlled, and the GPU
 * UUID is what proves a running process is that service and not a lookalike
 * on another card: both must be configured.
 *
 * @param configuration  The validated-on-entry execution configuration.
 * @param runner         Runs the ssh commands; NULL for the real runner.
 * @return The controller; NULL with a pending error.
 * @exception TrainingLauncherError when the configuration is invalid.
 * @exception InferenceServiceError when no manual wrapper or no GPU UUID is
 *            configured.
 */

struct ssh_inference_service_controller *
ssh_inference_service_controller_new(const struct training_execution_configuration *configuration,
				     struct training_launcher_command_runner *runner);

/**
 * @brief Finds the service and proves it is ours before reporting it as running.
 *
 * The process is matched on binary, model and port, then its GPU is compared
 * with the configured one: a match on the wrong GPU is "UNKNOWN", never our
 * service.
 *
 * @param self  The controller.
 * @return The result; "UNKNOWN" with detail "remote status failed" when the
 *         remote script fails. NULL with a pending error.
 * @exception InferenceServiceError when a configured value is unsafe to pass.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_status(struct ssh_inference_service_controller *self);

/**
 * @brief Stops the verified service: TERM to its whole process group, then wait.
 *
 * A service already stopped is returned as it is. Nothing is signalled
 * unless status positively identified the process as ours.
 *
 * @param self  The controller.
 * @return The state once stopped, or what it still is; NULL with a pending error.
 * @exception InferenceServiceError when the identity is not verified, the
 *            process group is invalid, or the remote stop fails.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_stop(struct ssh_inference_service_controller *self);

/**
 * @brief Starts the wrapper detached in its own session and waits for readiness.
 *
 * @param self  The controller.
 * @return The state once ready, or what it still is; NULL with a pending error.
 * @exception InferenceServiceError when the wrapper cannot be started.
 * @exception TimeoutError, OSError when ssh cannot be run or does not return.
 */

struct inference_service_result *
ssh_inference_service_controller_start(struct ssh_inference_service_controller *self);

/**
 * @brief Polls once a second until the service is gone, for at most the
 *        configured stop timeout, then reports whatever it still is.
 *
 * @param self  The controller.
 * @return The last status; NULL with a pending error.
 * @exception The ones of ssh_inference_service_controller_status().
 */

struct inference_service_result *
ssh_inference_service_controller_wait_stopped(struct ssh_inference_service_controller *self);

/**
 * @brief Polls once a second, up to 30 times, until the service is running
 *        and its health check answers, then reports whatever it is.
 *
 * @param self  The controller.
 * @return The last status; NULL with a pending error.
 * @exception The ones of ssh_inference_service_controller_status().
 */

struct inference_service_result *
ssh_inference_service_controller_wait_ready(struct ssh_inference_service_controller *self);

/**
 * @brief The controller as the generic handle.
 *
 * @param self  The controller.
 * @return A handle without an owner whose entries call the functions above.
 */

struct inference_service_controller *
ssh_inference_service_controller_as_controller(struct ssh_inference_service_controller *self);

/**
 * @brief Settings of the test double; start from
 *        FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT.
 */

struct fake_inference_service_controller_opts {
	bool running;
	enum gpu_workload_owner owner;
	bool stop_ok;    /**< false: stop raises. */
	bool start_ok;   /**< false: start raises. */
	bool release_ok; /**< false: stop reports success without freeing the card. */
};

/** @brief The default settings: a running, managed service whose every action succeeds. */

#define FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT                                   \
	{ .running = true, .owner = GPU_WORKLOAD_OWNER_BUSY_BY_MANAGED_INFERENCE,     \
	  .stop_ok = true, .start_ok = true, .release_ok = true }

/**
 * @brief Deterministic test double; it never executes a remote process.
 */

struct fake_inference_service_controller {
	bool running;
	enum gpu_workload_owner owner;
	bool stop_ok;
	bool start_ok;
	bool release_ok;
	int64_t stop_calls;
	int64_t start_calls;
};

/**
 * @brief Builds the double.
 *
 * @param opts  Settings; NULL for FAKE_INFERENCE_SERVICE_CONTROLLER_OPTS_INIT.
 * @return The double.
 */

struct fake_inference_service_controller *
fake_inference_service_controller_new(const struct fake_inference_service_controller_opts *opts);

/**
 * @brief RUNNING and READY with process group "1" while running, else STOPPED.
 *
 * @param self  The double.
 * @return The result, identity always verified.
 */

struct inference_service_result *
fake_inference_service_controller_status(struct fake_inference_service_controller *self);

/**
 * @brief Counts the call and stops, unless told to fail or not to release.
 *
 * @param self  The double.
 * @return The status afterwards; NULL with a pending error.
 * @exception InferenceServiceError when stop_ok is false.
 */

struct inference_service_result *
fake_inference_service_controller_stop(struct fake_inference_service_controller *self);

/**
 * @brief Counts the call and starts, unless told to fail.
 *
 * @param self  The double.
 * @return The status afterwards; NULL with a pending error.
 * @exception InferenceServiceError when start_ok is false.
 */

struct inference_service_result *
fake_inference_service_controller_start(struct fake_inference_service_controller *self);

/**
 * @brief The current status, at once.
 *
 * @param self  The double.
 * @return The result.
 */

struct inference_service_result *
fake_inference_service_controller_wait_stopped(struct fake_inference_service_controller *self);

/**
 * @brief The current status, at once.
 *
 * @param self  The double.
 * @return The result.
 */

struct inference_service_result *
fake_inference_service_controller_wait_ready(struct fake_inference_service_controller *self);

/**
 * @brief The double as the generic handle.
 *
 * @param self  The double.
 * @return A handle whose owner points at the double's owner field.
 */

struct inference_service_controller *
fake_inference_service_controller_as_controller(struct fake_inference_service_controller *self);

#endif
