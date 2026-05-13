# Public Release Secret Audit

This release package intentionally excludes local credentials and machine logs.

Excluded from the public repositories:

- `include/local_secrets.h`
- `wakestick-secret.txt`
- `wakestick-public-bookmark.txt`
- `wakestick-provision-result.txt`
- `wakestick-provision-summary.txt`
- `wakestick-*.log`
- `server/wakeup/config.php`
- generated `server/wakeup/wake-queue.json`
- generated `server/wakeup/wake-status.json`

Included examples use `CHANGE_ME...` placeholders and `https://example.com`.

Before pushing, it is still worth running:

```powershell
rg -n "YOUR_REAL_DOMAIN|REAL_TOKEN_PREFIX|BEGIN PRIVATE|local_secrets.h" .
```

The only acceptable matches should be documentation explaining what not to
publish, `.gitignore`, and placeholder/sample references.