# Pont ChatGPT ↔ SPEAR — rapport de passation

Date : 2026-12-03
Branche : `feat/chatgpt-bridge` (locale), commit `619ab66`
« bridge: drive a real SPEAR session from ChatGPT over MCP »

## État

| Étape | État |
|---|---|
| Implémentation | faite |
| Tests unitaires (14) | passent |
| Suites existantes concernées | passent (architecture, documentation, environnement, tours client, harness client, MCP corpus) |
| Essai réel sur l'endpoint REDS (:8082) | réussi |
| Commit sur branche | fait, en local seulement |
| Push / PR / merge | **non fait** : pas d'accès GitHub dans cet environnement |

Les autres problèmes de SPEAR signalés (harness trop restrictif, mécanismes
normatifs ARM injectés dans des tâches ordinaires) n'ont **pas** été touchés,
comme demandé.

## Ce qui a été livré

- `client/cli/chatgpt_bridge.py` : serveur MCP HTTP, bibliothèque standard
  uniquement.
- `client/spear-bridge.sh` : lanceur. Il lit `local.conf` / `machine.env`
  comme `spear-chat.sh`, pour que le pont et les sessions lancées
  s'accordent sur `SPEAR_STATE_DIR`.
- `client/tests/test_chatgpt_bridge.py` : 14 tests (faux lanceur au
  comportement de `rag_chat`, faux état d'audit, HTTP, jeton).
- `client/cli/rag_chat.py` : la seule modification de SPEAR (voir plus bas).

### Chemin d'exécution préservé

Le pont lance `spear-chat.sh` lui-même, stdin/stdout sur des pipes, dans un
groupe de processus dédié. Tout ce qui suit s'exécute donc exactement comme
dans un terminal : sélection du backend, re-exec sous `user@.service`,
SpearHost, sandbox bubblewrap, politique de commandes et mode de permissions.
Le pont tourne hors du sandbox, comme le terminal, et n'ouvre aucun chemin
qui le contourne.

### Outils exposés

| Outil | Rôle |
|---|---|
| `start_session` | lance spear-chat dans un répertoire sous `--root` ; rend la console jusqu'au premier prompt |
| `send` | envoie un message, une réponse à une question en cours de tour (approbation…) ou une commande opérateur (`/…`, `!…`) ; attend la fin du tour (≤ 110 s) |
| `wait`, `read_output` | attente / lecture de la console, paginée par curseur, sans séquences ANSI |
| `interrupt` | SIGINT au groupe, comme Ctrl-C |
| `stop_session` | `exit`, puis SIGTERM, puis SIGKILL |
| `list_sessions` | sessions du pont et sessions d'audit SPEAR |
| `tool_results` | chaque appel d'outil : arguments, statut, **résultat complet** (relu dans le result store, avec vérification du hash, quand le modèle n'a vu qu'une coupe) |
| `model_turns` | chaque réponse du modèle : texte, appels d'outils, finish reason (`SPEAR_RECORD_TURNS`) |
| `transcript` | conversation du snapshot de session |
| `trace` | trace runtime JSONL (`SPEAR_TRACE`) |
| `result` | octets bruts d'une référence `result_<sha256>` |

Tout ce qui est volumineux est paginé (`cursor`, `more`) : rien n'est coupé
sans que ce soit signalé.

### Sources lues (lecture seule)

- `$SPEAR_STATE_DIR/audit/sessions/<id>/snapshot.json` : trajectoire complète.
- `$SPEAR_STATE_DIR/audit/tool-results/` : sorties intégrales.
- `$SPEAR_STATE_DIR/bridge/sessions/<id>/` : `console.log`, `trace.jsonl`,
  `turns.jsonl`, propres à chaque session du pont.

À savoir : le snapshot final de SPEAR ne garde que la requête dans
`conversation`, pas les tours intermédiaires. C'est pour cela que le pont
active `SPEAR_RECORD_TURNS`, qui ne fait qu'observer. Bonus : `turns.jsonl`
est un enregistrement que `--replay` sait rejouer, ce qui permet de tester
une modification du harness sans le modèle.

### Modification de `rag_chat.py`

Sur un pipe, chaque ligne devenait un tour séparé. Un message entouré des
marqueurs bracketed-paste (`ESC[200~` … `ESC[201~`) est maintenant lu en
entier. Rien ne change pour le terminal. Vérifié en réel : un message de
4 lignes a été reçu comme un seul tour.

## Sécurité

- Écoute sur `127.0.0.1` par défaut.
- Jeton exigé, dans l'URL (`/mcp/<jeton>`) ou en `Authorization: Bearer`,
  comparé en temps constant. Il est stocké en 0600 dans
  `$SPEAR_STATE_DIR/bridge/token` ; `SPEAR_BRIDGE_TOKEN` le remplace,
  `--new-token` le renouvelle. Le chemin n'apparaît jamais dans les logs.
- Répertoires de travail limités à `--root`.
- Drapeaux qu'un client peut ajouter par défaut : `--fresh`, `--here`,
  `--single-root`, `--corpus`/`--project`/`--checkout`, `--with`,
  `--without`. Un mode de permissions (`--auto`, `--bypass-permissions`…)
  doit être autorisé par l'opérateur avec `--allow-arg`. `--spear-arg`
  impose des drapeaux à toutes les sessions.
- Identifiants d'audit et références de résultat validés : aucun accès à un
  chemin arbitraire.
- SIGTERM/SIGINT : le pont termine ses sessions au lieu de les laisser
  orphelines.

Risque résiduel : quiconque a l'URL pilote SPEAR sur la machine, dans les
limites du sandbox et du mode de permissions choisi.

## Mise en service

```sh
client/spear-bridge.sh --root ~/soo            # port 8765 par défaut
cloudflared tunnel --url http://127.0.0.1:8765  # ou ngrok ; à lancer soi-même
```

Dans ChatGPT, en mode développeur, ajouter le connecteur
`https://<tunnel>/mcp/<jeton>`, sans authentification.

## Essai réel

Session `--fresh --here` dans un répertoire temporaire (safe mode), via HTTP :
- démarrage jusqu'au prompt : idle, bannière complète ;
- question de 4 lignes : un seul tour, réponse correcte ;
- `tool_results` : `search_files` et `read_file` avec leurs résultats complets ;
- `model_turns` : 3 tours (2 appels d'outils, 1 réponse finale) ;
- `trace` : événements présents ;
- `stop_session` : `exited (0)`. SIGTERM au pont : la session SPEAR se termine.

Deux défauts trouvés pendant les essais et corrigés avant le commit :
une réponse à une question en cours de tour était comptée comme un nouveau
tour (la session ne redevenait jamais `idle`), et SIGTERM laissait les
sessions orphelines.

## Reste à faire

1. **Push, PR, merge.** Cet environnement n'a ni `~/.ssh`, ni `gh`, ni jeton
   (`Host key verification failed`). Le commit existait aussi en patch,
   dans un répertoire temporaire effacé depuis.
   Depuis une machine qui a l'accès :
   ```sh
   git am <patch>    # ou récupérer la branche feat/chatgpt-bridge
   git push -u origin feat/chatgpt-bridge
   gh pr create --fill --base main
   gh pr merge --merge
   ```
   Remote Control a été activé, mais aucune session de ton host n'était
   visible d'ici au moment de ce rapport.
2. Supprimer, si tu veux, les sessions de test dans
   `~/.local/state/spear/bridge/sessions/` et leurs sessions d'audit.
3. Non vérifié : un vrai connecteur ChatGPT à travers un tunnel. Seuls des
   appels HTTP locaux ont été testés. Le délai d'attente par défaut de
   `send`/`wait` (45 s, maximum 110 s) devra peut-être être ajusté au délai
   d'appel d'outil de ChatGPT.
