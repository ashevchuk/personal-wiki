---
title: Markdown
tags: [demo]
visibility: private
type: note
created: 2025-01-06T09:00:00Z
updated: 2025-02-06T09:00:00Z
---
Standard Markdown works, including tables and task lists. Raw HTML doesn't:
it is shown as text.

## Text

**Bold**, *italic*, ~~struck through~~ and `inline code`.

> A quote.

1. First
2. Second
   - Nested

## Table

| Component | Role |
|---|:-:|
| SQLite | index |
| Markdown files | source of truth |

## Checkboxes

- [x] Write this sample
- [x] Close every box, so it adds nothing to `todos: open` queries

An open box is written `- [ ] Not done yet`.

## Highlighted code

Name the language after the opening backticks:

```python
def greet(name: str) -> str:
    return f"Hello, {name}!"
```

```cpp
#include <iostream>

int main() {
  std::cout << "Hello\n";
}
```

```sql
SELECT title FROM documents ORDER BY updated_at DESC LIMIT 5;
```
