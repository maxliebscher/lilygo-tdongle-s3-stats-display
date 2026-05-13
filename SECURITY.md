# Security

This project is designed so the ESP32 never needs to expose its local admin
interface to the public internet.

Do not publish these local files:

- `include/local_secrets.h`
- `wakestick-secret.txt`
- `wakestick-public-bookmark.txt`
- `wakestick-provision-result.txt`
- `server/wakeup/config.php`
- generated `wake-queue.json` or `wake-status.json`

Use long random tokens for browser/admin access, device polling and the
optional stats endpoint. Treat bookmark URLs as credentials.

For public remote wake, host only `server/wakeup` on PHP webspace. The web host
stores a one-time wake request. The dongle polls it from inside the LAN and
sends the Wake-on-LAN packet locally. Do not port-forward the ESP32 web UI.

The PHP relay ships with `robots.txt`, an Apache `.htaccess` and noindex
headers. These reduce accidental indexing, but they are not access control.
Tokens are still required.