---
name: sfs-api
description: Use before writing or changing C++ that uses the Segfault Simulator (SFS) engine API - game scripts (systems, services, game objects, components, scriptable objects) in samples/ or a game project, or engine runtime code. Maps each job (linking entities, finding entities, talking between systems, raycasts, spawning, sound, UI, saves) to the SFS API and header that does it, so nothing is re-invented by searching, scanning or keeping lists.
---

# SFS API by job

1. Read `docs/api-by-task/index.md` before writing code. It lists, for each job, the SFS API to use, its header and
   the docs page that explains it. Follow the linked page for anything you haven't used before.
2. Before writing a helper that searches, keeps its own list of entities, or stores a link as a field to scan, find
   the row for that job: SFS has a link, query or event for it (relationships, entity fields, `With<>`, observers,
   events).
   - What an entity belongs to (the enemy a hit bone or collider is part of) is
     `sfs::hierarchy::findAncestor<Enemy>(hit)`, and a part below it is `findDescendant<Tag>(entity)` or
     `findChild<Tag>(entity)`. Never hand-write a loop over `parentOf` or the children, and never wrap these in a
     game helper: call them where they're needed.
   - A loop comparing an array's entries, or every row's field, with an entity you hold means a link is missing: make
     it a relationship and walk `target.relations<R>()`.
3. Include each engine header you use (`<engine/...>`), not `<sfs/sfs.h>`.
4. When done, run `sfs-lsp --check` on the files you changed and fix what it reports (`sfs-lsp --fix RULE PATH` applies
   many fixes).
