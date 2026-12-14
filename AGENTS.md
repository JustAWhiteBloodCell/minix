# Instructions for agents

This file gives the rules for work in this repository. Agents use this file.
Do not add a CLAUDE.md file.

## Goal

This repository is MINIX-CS, a MINIX 3 spin. The near goal is the LXQt
desktop. The north star is Debian/MINIX-CS, with Linux driver domains. See
`docs/roadmap.md` for the goals and the work items.

## Issues and regression tests

1. When you find an issue, find its root cause before you change code.
2. Write a test that shows the root cause, not only the symptom. For
   example, if `sh` fails in `free()`, the test must show the incorrect
   state that causes the failure, not only that `sh` failed.
3. Make sure that the test fails before the fix and passes after the fix.
4. Keep the test as a regression test. Add it to a harness suite, so that
   `harness/bin/mxh test` runs it. Put guest programs in `harness/guest`.
5. If the issue was there before your change, write the test also. Record
   the issue and its test in the commit message.
6. If a node stops or does not answer, do not stop it at once. Make a
   capture (`harness/bin/mxh capture NODE`) and examine it with
   `harness/bin/mxh inspect`. See "Captures of stuck nodes" in
   `harness/README.md`.

## Code

* Write clean code. When you change code, leave it better than you found it.
* Comments tell what the code does and why. Do not put change history in
  comments or in documents ("the old value was", "no longer", "now uses").
  Change history goes in the commit message.
* Before each commit, examine the added lines for history wording.

## Documents

* Write all documents and comments in ASD-STE100 Simplified Technical
  English.

## Build and test

* Build with `harness/bin/mxh build --x11`. Do not change source files while
  a build runs.
* Test on a node with a new disk: `harness/bin/mxh destroy NODE`, then
  `harness/bin/mxh up NODE`.
* Run the `smoke` suite for each change. Run the suites that apply to the
  change, for example `threads` or `posix`. Compare the results with a
  node that runs the build before the change.
* See `harness/README.md` for all commands.

## Commits

* Commit a milestone when its tests pass.
* You can push milestones to the work branch and to `master`.
