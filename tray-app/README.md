# wiki-tray

A system-tray chat client for the wiki's remote agent (`POST /mcp/agent`).
Press a hotkey, type what you want, and the wiki's own LLM searches,
reads, creates documents and closes tasks for you. Whatever is on the
clipboard can go along with the request, so "turn this into a note" is
one keystroke away from any application.

![Agent reply rendered as markdown, with a selection](docs/screenshot-markdown.png)

![Clipboard offer and a created task](docs/screenshot-clipboard.png)

## Features

- Global hotkey (default `Ctrl+Alt+W`) or a tray-icon click opens the
  window; `Escape` or the close button hides it again. The tray menu's
  **Quit** exits.
- Replies are rendered as markdown: headings, emphasis, inline code and
  code blocks, links, lists, quotes, rules and tables.
- Select text in a reply with the mouse and press `Ctrl+C` to copy it as
  the source markdown.
- When the window opens with text on the clipboard, it offers that text:
  **Include** appends it to your next message, **Dismiss** ignores it.
- Preset buttons send a configured prompt in one click; `Shift`+click puts
  the prompt into the input box to edit first.
- Each time the window opens, a new conversation starts.
- Only one instance runs: starting it again shows the running instance's
  window.
- Terminus (TTF) Bold, drawn from the font's 24 px bitmap strike, the way
  a terminal shows it without antialiasing.

## Requirements

- Linux with an X11 session and a StatusNotifierItem tray host (KDE
  Plasma has one).
- A wiki server with remote MCP enabled, an LLM configured (`[llm]`), and
  a bearer token whose **Agent access** checkbox is on (Account page). See
  [Remote agent endpoint](../docs/mcp.md#remote-agent-endpoint).

## Configuration

The first start creates `~/.config/wiki-tray/config.toml` and exits.
Fill in the token and start it again:

```toml
[server]
url = "https://wiki.example.com/wiki"   # the wiki's base URL, subpath included

[auth]
token = "<bearer token with Agent access>"

[hotkey]
binding = "Ctrl+Alt+W"   # modifiers: Ctrl, Alt, Shift, Super

[[prompts]]
label = "Public EN"
text = "Make a public document in English"

[[prompts]]
label = "Private EN"
text = "Make a private document in English"
```

The file holds a secret, so it must be readable by you alone
(`chmod 600`); wiki-tray refuses to start otherwise.

## Building

wiki-tray takes its dependencies from vcpkg in manifest mode
(`vcpkg.json`), like the server. From the repository root, with vcpkg
cloned as described in the main [README](../README.md) (a full clone,
not `--depth 1`):

```sh
cmake -S tray-app -B tray-app/build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build tray-app/build
```

The binary is `tray-app/build/wiki-tray`. Started from there, it finds its
font and icons in `tray-app/resources/`.

## AppImage

```sh
tray-app/package-appimage.sh
```

This packs the built binary, the font and the icons into
`tray-app/build/wiki-tray-x86_64.AppImage`. On first use it downloads
[linuxdeploy](https://github.com/linuxdeploy/linuxdeploy) into
`tray-app/build/.linuxdeploy/` and refuses to run it if the file does not
match the pinned SHA-256.

## License

The bundled font is Terminus (TTF), under the SIL Open Font License 1.1:
[resources/TerminusTTF-LICENSE](resources/TerminusTTF-LICENSE).
