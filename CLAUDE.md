# Working on Ditto

## No Python

Python is forbidden in this repository, for code, the build, test tools and
scripts alike.  Write them in C, or in POSIX shell where that is genuinely
simpler.  Do not add .py files, and do not run Python while working on Ditto,
not even a throwaway script for editing or analysis.  The test tools that are
still .py are being ported to C; port one rather than extend it.

## Commits

- Commit only when the build and the tests that touch your change pass
  (make check, make test, and the check-* targets for what you changed).
- End commit messages with the Co-Authored-By line for Claude.
- No history rewrites or force pushes on main.
