# Tiramisu Agent

Tiramisu Agent is a live terminal for your Xbox and your coding agent. Run Xbox commands, send prompts to a local Codex session, or connect an API model. The line above the input shows where your prompt goes.

## Install and start

From the Tiramisu root:

```sh
pipx install ./apps/tiramisu-agent
tiramisu --workspace .
```

1. Enter the IP address from Tiramisu's **Tools** tab to connect to your Xbox, or select **Skip** to use an agent on your host.
2. Select **Agent & model**, then choose **Local Codex session**, an API provider, or **Console only**. You can change this at any time.
3. Type your prompt and press **Enter** or click **Send**. For Xbox commands, type `/games` or click **Commands** to browse. The composer keeps your draft if it needs you to choose a prompt destination first.

`tiramisu --preview` opens an offline demo with labeled sample data. `--desktop` opens the legacy graphical interface (Tk and Pillow required). `--design-reference connect`, `provider`, or `console` displays the corresponding reference image.

## Connect your Xbox

Open **Xbox** or run `tiramisu --setup` to revisit connection setup. A validated connection is saved immediately. In the composer, `/connect XBOX_IP` or a bare IP also connects. The LAN API listens on port 9127 while the Xbox app is running. Use **Advanced Setup** for an authenticated gateway. You can also run `tiramisu --engine XBOX_IP`.

For an authenticated connection, run a gateway on a host that can reach the Xbox. Supply your own random bearer token through `TIRAMISU_ENGINE_TOKEN` in both terminal sessions.

```sh
tiramisu gateway --engine XBOX_IP:9127
tiramisu --use-gateway --engine http://127.0.0.1:8791 --workspace .
```

Gateway mutations require `--enable-actions` at startup. Non-loopback listeners require `--tls-cert` and `--tls-key` trusted by the client. The current console LAN API is the gateway's upstream and requires a trusted network. The gateway does not change the console's existing LAN server. The gateway exposes one authenticated JSON operation route at `POST /v1/operation`. Send `{"operation":"status","argument":""}` and read the `result` from `{"version":1,"result":...}`. The protocol permits only known console operations.

## Continue a local Codex session

Install the Codex CLI on the same host and sign in with `codex login`. Choose **Agent & model → Local Codex session**. Enter an existing local session UUID or leave it empty to start a new session. The model field is optional and follows your Codex configuration when empty.

```sh
tiramisu --workspace /path/to/Tiramisu --agent codex
tiramisu --workspace /path/to/Tiramisu --agent codex --session-id SESSION_UUID --model MODEL_ID
```

Prompts run through the installed CLI in read-only sandbox mode. Tiramisu displays the reply and remembers the session ID confirmed by Codex. Use `/session` to see the full ID, `/agent codex new` to start over, or `/model default` to restore Codex's model preference. Use a session saved on the current host. Close any other Codex window writing to the same session before continuing it here.

## Use an API model

Choose a provider in setup or with `/provider`, then set the model with `/model MODEL`. For OpenAI use `TIRAMISU_AI_KEY` or `OPENAI_API_KEY`. For an OpenAI-compatible service use `/provider compatible https://provider.example/v1` and pass its key in `TIRAMISU_AI_KEY` when required. To use an installed Ollama model, start Ollama on the same host, run `/provider ollama`, then set the name of a tool-capable model. The tool loop authenticates directly to the provider from the host, and the console never receives the provider key.

## Add Xbox tools to another coding client

Open **Agent & model** and choose an installed client labeled **install tools for its own composer**. **Install tools** registers the read-only Tiramisu MCP server with that client. Continue chatting in the client's own window and reload its tools if needed. You can also install these tools in Codex so it can query your Xbox.

The picker checks command paths, common user-level install locations, npm package metadata, and installed Cline and Roo Code editor extensions. Use `agents --add-client` for a private build or unusual install location. Clients without a registration adapter get a stdio configuration for their MCP settings.

```sh
tiramisu agents
tiramisu agents --register Hermes
tiramisu agents --add-client "My coding client" /absolute/path/to/client
```

The server runs as the local user and loads the console address and workspace from the Agent's saved settings. Credentials remain in each client's own configuration. For a manually launched server, `tiramisu mcp --workspace /path/to/Tiramisu` selects a workspace explicitly.

## Use the console

- `Ctrl+K` opens the command palette. `Ctrl+P` switches views, `Ctrl+B` toggles the sidebar, and `F1` shows commands and keybindings.
- `Enter` sends. `Ctrl+J` inserts a new line. `Ctrl+Up` and `Ctrl+Down` recall commands. `Tab` completes a unique command or moves focus. `Ctrl+C` interrupts a task.
- `/games` lists the console library. `/games TITLE` selects an installed title. `/launch` requests its launch. `/steam library` reads the connected account's library. `/install APPID` requests Tiramisu's native download flow for an authorized app.
- `/analyze PATH` reads PE architecture and imports. `/diagnose` reads the launch checkpoint, fault, API trail and renderer counters. `/logs` reads the bounded console tail. `/config` and `/profile TITLE` inspect the console configuration. Execute mode can update allowlisted fields with `/config FIELD VALUE` and game input with `/input MODE TITLE`.
- `/test` runs the repository's fixed compatibility test script. `/build` runs the fixed UWP builder in `out-agent` inside the selected source checkout. Both use the checkout's documented SDK and toolchain.
- `/theme` offers seven palettes. Pass `--no-color` for monochrome. `/settings` shows preferences. Use `/settings FIELD VALUE` to change one, such as `/settings density compact` or `/settings mode execute`. With an API model, use `/session save` and `/session resume` to store and restore conversation text locally.

## Permissions and evidence

**Observe** exposes bounded engine status and approved source areas. **Assist** adds reviewed local patch proposals and grants per-operation access to private tool inputs. **Execute** can apply a reviewed edit, run the fixed workspace scripts and request a console action. Interactive approval is required before a model can access private logs or run an action. A proposed edit applies only if the reviewed source bytes still match. Run scripts from a checkout you trust. The action log shows calls and outcomes.

A queued Play request and renderer counters are evidence of engine activity. The title matrix documents verified compatibility. The Performance view reports observed D3D11 Present rate and guest commit. The current adapter reports unavailable metrics explicitly. It does not ship a console shell, install packages through Device Portal, or execute arbitrary model-authored commands.

## Development checks

```sh
cd apps/tiramisu-agent
python -m pip install -e '.[test]'
python -m pytest -q
```
