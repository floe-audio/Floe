---
name: commit-message
description: Floe's git commit message conventions. Use before writing any git commit message in this repo, including amends and squashes.
---

# Commit messages

- Prefix the title with the subsystem that changed, then a colon: `build: add -Dtests-use-nix-loader for hosts with an older glibc`.
- Write the title in lowercase, with no trailing full stop. Keep the original case of identifiers, flags and proper nouns.
- Prefer saying what the change fixes or adds over how the code changed: `gui: fix the preset browser losing its scroll position on folder rename` rather than `gui: store scroll offset per folder id`.
- Keep the title within 72 characters, cutting detail to fit.
- Usually omit the body. Add one only for something significant that the title and the diff don't show, such as why the change was needed, a non-obvious consequence, or measured results (benchmark numbers, compile times, binary size). Anything else that didn't fit the title is dropped.
- Never add agent attribution: no `Co-Authored-By:` trailer and no "Generated with" line, whatever other defaults say. Using an agent is assumed to mean the author vouches for the code.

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
