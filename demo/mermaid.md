---
title: Mermaid diagrams
tags: [demo]
visibility: private
type: note
created: 2025-01-09T09:00:00Z
updated: 2025-02-09T09:00:00Z
---
A `mermaid` block becomes a diagram in the colors of the current theme.

## Flowchart

```mermaid
flowchart LR
    edit[Edit a file] --> watch[Watcher sees it]
    watch --> index[(Index)]
    index --> search[Search finds it]
```

## Sequence

```mermaid
sequenceDiagram
    participant B as Browser
    participant S as Server
    B->>S: GET /api/search
    S-->>B: Results
```

## State

```mermaid
stateDiagram-v2
    [*] --> Open
    Open --> Overdue: date passes
    Open --> Done
    Overdue --> Done
```
