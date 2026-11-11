# BountyBoard

A task marketplace built with Django and MySQL.

## Run locally

Install and start [Docker Desktop](https://docs.docker.com/desktop/). Open a terminal in the project folder.

```bash
docker compose up --build -d --wait
```

Open [http://127.0.0.1:5000](http://127.0.0.1:5000). The first start can take several minutes.

| Account | Username | Password |
| --- | --- | --- |
| Host | `hostdemo` | `Password123!` |
| Client | `clientdemo` | `Password123!` |

Use a normal browser window for one account and a private window for the other!!

To stop:

```bash
docker compose down
```

Start again with the first command. Your database and progress are saved.

## Share with teammates using ngrok

Only the host does this setup. Teammates open the shared link.

1. Create an [ngrok account](https://dashboard.ngrok.com/signup).
2. Copy `.env.example` to `.env`. Keep an existing `.env` if you already filled it in.
3. Edit these values in `.env` using your ngrok dashboard:

```dotenv
NGROK_URL=https://YOUR-DEV-DOMAIN.ngrok-free.dev
NGROK_AUTHTOKEN=YOUR-AUTHTOKEN
BB_PORT=5000
```

Keep `.env` private. If port 5000 is busy, use `BB_PORT=5001`.

Start sharing:

```bash
docker compose -f compose.yaml -f compose.share.yaml up --build -d --wait
```

Show the separate access password:

```bash
docker compose run --rm --no-deps config python scripts/show_share_access.py
```

Send teammates your `NGROK_URL` and the access username/password printed above. After the access prompt, use the demo accounts in the table.

Keep the host laptop awake, online, and running Docker. Everyone using this link shares the host's demo database.

Check the public link:

```bash
docker compose exec web python scripts/check_shared_demo.py
```

Stop sharing:

```bash
docker compose -f compose.yaml -f compose.share.yaml down
```

To return to local testing, stop sharing and run the local start command.

## Demo seed

A fresh database gets two demo accounts and seven sample tasks automatically. To add missing samples again:

```bash
docker compose run --rm setup python manage.py seed_demo
```

Existing sample task progress is preserved.

## Update the app

Pull changes, then repeat the start command for your chosen mode.

```bash
git pull
```

## Troubleshooting

```bash
docker compose logs --tail=100
```

For ngrok errors:

```bash
docker compose -f compose.yaml -f compose.share.yaml logs --tail=100 ngrok
```

## Existing host laptop

The laptop already configured without Docker uses its existing native MySQL database. Its current ngrok access password is in `data/ngrok-demo/share_password`.

Stop or resume that running setup during the current login session:

```bash
systemctl --user stop bountyboard-shared
systemctl --user start bountyboard-shared
```

The Docker commands above create a separate demo database.
