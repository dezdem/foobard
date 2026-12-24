# systemd user service

The project includes a systemd user service for running the foobar2000
MPRIS bridge in the background.

## Requirements

- A working foobard build.
- systemd user session.
- The executable at `~/builds/foobard/build/foobard`.

## Installation

Copy the service file into the user's systemd configuration directory:

```bash
mkdir -p ~/.config/systemd/user
cp systemd/foobard.service ~/.config/systemd/user/
```

If the repository is not located at `~/builds/foobard`, edit **ExecStart**
in the service file to point to the actual executable location.

Reload systemd and enable the service:

```bash
systemctl --user daemon-reload
systemctl --user enable --now foobard.service
```

## Management

Check status:

```bash
systemctl --user status foobard.service
```

View logs:

```bash
journalctl --user -u foobard.service
```

Follow logs:

```bash
journalctl --user -u foobard.service -f
```

Restart:

```bash
systemctl --user restart foobard.service
```

Stop:

```bash
systemctl --user stop foobard.service
```

Disable:

```bash
systemctl --user disable --now foobard.service
```

The service uses `Restart=on-failure` with a two-second restart delay.
