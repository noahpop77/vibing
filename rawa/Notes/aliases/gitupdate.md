# gitupdate

```bash
gitupdate <commit message>
```

> Stage all changes, commit, and push to `origin main`

Quick one-command Git workflow (supports `gitupdate --help` for usage). Runs:

```bash
git add .
git commit -m "$*"
git push origin main
```

> All arguments after `gitupdate` are joined into the commit message automatically.
