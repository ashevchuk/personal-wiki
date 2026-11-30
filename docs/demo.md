# Demo documents

The [`demo/`](../demo) folder has one small, working document per feature.
Open a file here to see its source, or [copy the folder](#try-them-in-your-wiki)
into your vault to see it in action. GitHub renders Mermaid diagrams and
`math` blocks. `latex`, `circuit` and `query` blocks, wiki links, image
attachments and YouTube players need the wiki.

To use a block, start a fenced code block and write its name right after
the three backticks, with nothing after it:

````
```mermaid
flowchart LR
    A --> B
```
````

## Content

| Document | Shows |
|---|---|
| [`markdown.md`](../demo/markdown.md) | Text, table, checkboxes, highlighted code |
| [`mermaid.md`](../demo/mermaid.md) | Flowchart, sequence and state diagrams |
| [`circuit.md`](../demo/circuit.md) | A running RC filter |
| [`math.md`](../demo/math.md) | Formulas in `math` and `latex` blocks |
| [`media.md`](../demo/media.md) | An attached image and a YouTube player |

### Highlighted code

Put one of these names after the backticks: `bash` (`sh`), `c`, `cpp`,
`css`, `go`, `html`, `javascript` (`js`), `json`, `python` (`py`), `rust`,
`sql`, `toml`, `typescript` (`ts`), `yaml` (`yml`). Any other name shows
the code without colors.

### Checkboxes

`- [ ] text` is open and `- [x] text` is closed. `todos:` queries count
every line that starts this way, even inside a code block.

### Mermaid diagrams

Use a `mermaid` block and [Mermaid's syntax](https://mermaid.js.org/intro/).

### Circuits

1. Build the circuit in the
   [CircuitJS simulator](https://www.falstad.com/circuit/).
2. Export it as text from the **File** menu.
3. Paste the result, from `<cir ...>` to `</cir>`, into a `circuit` block.

### Math

Use a `math` or `latex` block and
[KaTeX's syntax](https://katex.org/docs/supported.html), without `$`. A
formula always takes its own line: `$...$` inside text isn't rendered. An
invalid formula is shown as red source text.

### Images and video

- **Image:** `![description](assets/<path in the vault>)`. The editor adds
  this link when you drop in or attach a file.
- **YouTube:** `![youtube](<video link>)`. Links to `youtube.com/watch`,
  `youtu.be`, Shorts and embeds work. Any other link stays an ordinary
  image.

## Links and queries

| Document | Shows |
|---|---|
| [`links-a.md`](../demo/links-a.md), [`links-b.md`](../demo/links-b.md) | Wiki links, a missing document, backlinks, the graph |
| [`query.md`](../demo/query.md) | Lists, search, checkboxes, links and tasks |

- **Wiki links:** `[[path/to/document]]` or `[[path/to/document|text]]`.
  The path starts at the top of the vault; `.md` is optional.
- **Queries:** every key is described in
  [`query-blocks.md`](query-blocks.md).

## Calendar, tasks and bookmarks

| Document | Shows |
|---|---|
| [`event.md`](../demo/event.md) | An event that repeats three times |
| [`task.md`](../demo/task.md) | A finished task |
| [`bookmark.md`](../demo/bookmark.md) | A document with `type: bookmark` |

More: [`calendar.md`](calendar.md), [`tasks.md`](tasks.md).

## Try them in your wiki

The links and queries in the documents expect the folder to be `demo/` at
the top of the vault. From a checkout of this repository, on the server,
with the default paths and the `wiki` user:

```sh
sudo -u wiki test ! -e /opt/wiki/vault_data/demo &&
  tar -cf - demo | sudo -u wiki tar -xf - -C /opt/wiki/vault_data
```

If `demo` already exists, this copies nothing. Don't merge the two folders:
rename the existing one in the wiki first. The server indexes the new
documents within a few seconds.

- **Private:** only the signed-in admin sees them, but they do appear in
  your search, tags and graph.
- **No clutter:** the event and the task are in the past, and every
  checkbox is closed. They don't affect your current calendar, overdue
  tasks or `todos: open`.
- **Removal:** delete the documents in the wiki (they go to the trash), or
  delete the `demo` folder from the vault.
