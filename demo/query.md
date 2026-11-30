---
title: Query blocks
tags: [demo]
visibility: private
type: note
created: 2025-01-10T09:00:00Z
updated: 2025-02-10T09:00:00Z
---
A `query` block is a live table, updated every time the page opens. Each
one here is limited to the `demo/` folder.

## Documents, newest first

```query
folder: demo/
sort: updated
limit: 5
```

## Chosen columns, no header

```query
folder: demo/
type: note
columns: title, tags
header: false
```

## Full-text search

```query
search: diagram
folder: demo/
```

## Documents no other document links to

```query
folder: demo/
orphans: true
```

## Closed checkboxes

```query
todos: done
folder: demo/
```

## External links

```query
links: true
folder: demo/
```

## Finished tasks

```query
tasks: done
folder: demo/
```
