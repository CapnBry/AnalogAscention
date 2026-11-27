# Security

Please report a security problem privately, through GitHub's "Report a vulnerability" on this repository's
Security tab (private vulnerability reporting), not in a public issue. You will get an answer within a week; there
is no bug bounty.

What is in scope, and how the parts are exposed:

- `analogascention-ctl` and `S75analogascention` run as root on the box; they read `/etc/analogascention.conf`, the
  marker `/etc/analogascention.mode`, and the box's radio config, and write under `/run/analogascention`.
- The receiver runs as root, opens the radio's character device, the display and `/dev/mem` (only for the opt-in
  Refresh Sync, with fpvOS's own checks), and listens on no network port. Its debug hooks (files in `/tmp`) are
  off unless `AA_DEBUG_HOOKS=1`.
- The radio image runs on the AR8030 radio's own processor, from RAM only: it is uploaded at each start of analog
  mode and gone at the next radio start or reboot. Nothing is written to the radio's flash or the box's NAND, so a
  reboot always brings back the box's own firmware.

Security problems in fpvOS itself (its network services, the image) belong to fpvOS: https://github.com/gehee/fpvOS.
