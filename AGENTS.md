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

## The harness

The harness (`harness/bin/mxh`) builds MINIX-CS, runs it in QEMU nodes,
and tests it. `harness/README.md` describes all commands. These rules
tell how to use it.

### Builds

* amd64 is the target. Build with `harness/bin/mxh build --arch amd64`.
  Add `--smp` for SMP and `--x11` for X11 when the change needs them.
  Build i386 only when it helps the amd64 work.
* Do not change source files while a build runs.
* The build takes its sources from the checkout that holds
  `harness/bin/mxh`, and writes its objects and snapshots to the state
  directory: `.mxh` of that checkout, or `MXH_STATE`. Thus:
  * In a git worktree, build without `MXH_STATE`. The first build in a
    new state directory is a full build (approximately 30 to 60 minutes).
  * For the first build in a new worktree, add `--prebuilt`. The build
    then installs the packages that the CI computer published for an
    earlier commit of master, and builds only the kernel and the services
    (approximately 3 minutes). If other files changed after that commit
    (a header, a library, a command, a makefile), or the build tools are
    not in the cache, it makes a full build. See "Builds from published
    packages" in `harness/README.md`. After the first build, build without
    `--prebuilt`.
  * Never build with `MXH_STATE` set to the state directory of a
    different checkout. The build then writes the objects and the
    `latest` snapshot of that checkout with your sources.

### Nodes

* The nodes are shared by all agents. Use only the nodes that you
  were given:

  | Nodes | User | State directory |
  |---|---|---|
  | `node1` | The user (manual work). Do not touch it. | harness worktree |
  | `node3` | The user (X11). Do not touch it. | harness worktree |
  | `node2` | The harness agent (interactive work). | harness worktree |
  | `node4` to `node13` | The `mxh check` runs of the harness agent. | harness worktree |
  | `node14` to `node16` | A second agent (interactive work and `mxh check`). | main checkout |

  The state directory of the harness worktree is
  `.claude/worktrees/minix-qemu-harness-fc37a6/.mxh`. The state directory
  of the main checkout is `.mxh`. Each state directory has its own nodes:
  a node name in one state directory is not the same node as that name
  in the other.

  Before you use other nodes, agree with the other agents.
* To use a node of a different checkout, set `MXH_STATE` to the state
  directory of that node for `up`, `exec`, `push`, `pull`, `test` and
  `check`.
* To start such a node with a build of your checkout, copy the snapshot
  directory (not a link) to the `builds` directory of that state directory
  with a unique name, then use `mxh up --build NAME NODE`. A node keeps the
  snapshot that it was created with: use `mxh destroy NODE` first.
* `mxh destroy` also removes the settings of the node (`--share`,
  `--cpus`, `--memory`). Give them again to `mxh up`.
* Test on a node with a new disk: `mxh destroy NODE`, then `mxh up NODE`.

### Commands on a node

* `mxh exec NODE -- CMD` runs a shell command as root. Only one command
  at a time can use the agent of a node.
* Give absolute host paths to `mxh push` and `mxh pull`.
* The node has a C compiler (`cc`). To examine a behavior of the system,
  write a small C program, push it, and compile and run it on the node.
* A program that waits (for example in `waitpid` or `read`) must have a
  time limit (`alarm(2)`). Otherwise the command does not end.
* For a program that needs a terminal, run it with
  `harness/guest/tools/ptyrun.c`. Compile it on the node with `-lutil`.
* If a node stops or does not answer, make a capture first (see "Issues
  and regression tests").

### Real hardware

* To start MINIX-CS on a real computer, use the USB image and a JetKVM.
  See "Real computers with a JetKVM" in `harness/README.md`. Do not put
  the address or the password of the JetKVM in the repository.

### Tests

* Run the `smoke` suite for each change. Run the suites that apply to the
  change, for example `regress`, `threads`, `posix`, `bash` or `dtrace`.
* Compare the results with the build before the change. Run both checks
  at the same time, each with its own nodes:
  `mxh check --build NEW --nodes node14,node15` and
  `mxh check --build OLD --nodes node16`. A check uses only nodes that do
  not run: stop your nodes first (`mxh down`).
* A regression check is a guest program in `harness/guest/regress` and an
  entry in `REGRESS_CHECKS` in `harness/mxh/suites.py`: a title, the
  command that compiles the program and the command that runs it. The
  comment at the top of the program tells what it checks and the root
  cause. The program writes a `FAIL:` line for each failure and exits
  with a status that is not 0 if a check fails.
* For benchmarks, use the same host and the same node settings for the
  results that you compare, and stop other heavy work on the host.

### Other agents

* More than one agent can work in this repository at the same time.
  Before you change the files of an area that a different agent works
  on, tell that agent.
* When you find an issue outside your task, tell the agent that works in
  that area. Give the symptom, the root cause if you know it, and how to
  see it.

## Commits

* Commit a milestone when its tests pass.
* You can push milestones to the work branch and to `master`.
