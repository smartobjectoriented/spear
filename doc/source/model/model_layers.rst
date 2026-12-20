.. _model_layers:

================
Inside the model
================

What ``llama-server`` computes between a question and its answer, from a token
down to one stored weight.  SPEARKA does not take part in it: it only exchanges
text with the server.  The figures are those of the served model,
Qwen4-35B-A3B, read from its GGUF file; the order of the operations is the one
of ``src/models/qwen4exp.cpp`` in llama.cpp.

.. figure:: /img/SPEARKA-Model-Layers.svg
   :width: 100%
   :alt: From a token to the weights: the 40 blocks, the two token mixers, the
         mixture of experts, and the Q8_0 storage of a weight

   From left to right, from the whole path down to one stored number.

From a token to the next one
============================

The text becomes tokens, and each token a row of 2,048 numbers.  Four copies of
that row cross 40 blocks, which transform them; a last matrix turns the result
into one score per token of the vocabulary, from which the next token is drawn.
It goes back to the start, and the answer grows by one token.

One block
=========

Every block does two things.  A **token mixer** brings in what earlier tokens
said; a **mixture of experts** then works on each token alone.  Before each, the
four copies are mixed into one vector; after each, the result is added back to
the four, with a weight that depends on the token.

.. list-table::
   :header-rows: 1
   :widths: 22 39 39

   * -
     - Recurrent, 30 blocks
     - Attention, 10 blocks
   * - Earlier tokens
     - summed up in a memory of fixed size, partly forgotten and corrected at
       each token
     - looked up one by one, among the 2,048 an indexer selects
   * - When the text grows
     - same size
     - the KV cache grows

An **n-gram memory** adds, before block 1 alone, what is known of the last two
and three tokens.  With 20.5 billion numbers it is more than a third of the
model, in one table that is read and never multiplied as a whole.

Mixture of experts
==================

A block has 256 experts, small networks of 3.1 million weights.  A router scores
them for each token and the best 8 run, beside one shared expert that always
does.  This is why a model of 35 billion weights answers at the cost of one of
a few billion.

Down to a weight
================

Nearly all the work is the product of a matrix and a vector.  The large
matrices are stored in Q8_0: blocks of 32 integers of 8 bits with one scale,
34 bytes in place of 128, and a weight is the scale times its integer.  Small
tensors stay in 16 or 32 bits, and the n-gram table is on 4 bits.

The weights never change while the model answers.  What changes is the memory
of the recurrent blocks and the KV cache: that is the conversation, and the
reason why each slot of the server has its own.
