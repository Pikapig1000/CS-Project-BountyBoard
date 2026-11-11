"""Print the team gate credentials to the person hosting the demo."""
from pathlib import Path

password = Path("/run/tunnel-config/share_password").read_text().strip()
print("Shared demo access username: bountyboard")
print(f"Shared demo access password: {password}")
print("After passing this gate, sign in to BountyBoard with your demo account.")
