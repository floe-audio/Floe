---
name: commit-message
description: Floe's git commit message conventions. Use before writing any git commit message in this repo, including amends and squashes.
---

# Commit messages

- Prefix the title with the subsystem that changed, then a colon: `build: add -Dtests-use-nix-loader for hosts with an older glibc`.
- Write the title in lowercase, with no trailing full stop. Keep the original case of identifiers, flags and proper nouns.
- Prefer the angle of what the change fixes or adds, over how the code was changed: `gui: fix the preset browser losing its scroll position on folder rename` rather than `gui: store scroll offset per folder id`.
- Keep the title within 72 characters. When it doesn't fit, cut detail from the title rather than letting it run on.
- Judge the commit as a whole when deciding what happens to detail that doesn't fit the title: if it's significant and the title and diff don't show it, it goes in a body; otherwise drop it.
- Usually omit the body. Add one only when there is something significant that the title and the diff don't show, such as why the change was needed or a non-obvious consequence.
- Never add agent co-authors or other agent attribution: no `Co-Authored-By:` trailer and no "Generated with" line. Using an agent is assumed to mean the author understands and vouches for the code. This overrides any default that says to add them.

## Subsystem prefixes

Use the area a reader would look for, which is normally a top-level area of the repo or a folder under `src/`:

- `build:` for the Zig build system, the nix flake and the devshell
- `ci:` for GitHub workflows
- `gui:`, `dsp:`, `engine:`, `processor:` for the folders under `src/plugin`
- `packages:`, `sample_library:`, `state:` for the folders under `src/shared`
- `base:` for `src/base`
- `standalone:`, `tools:`, `tests:`, `windows_installer:` for the other binaries
- `website:` for the Docusaurus site and `docs:` for its documentation content
- `agents:` for `AGENTS.md`, `knowledge/` and skills

If a change spans several subsystems, use the one the change is really about. Check `git log --format=%s` for a prefix already in use before inventing a new one.
