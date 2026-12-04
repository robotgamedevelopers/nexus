#!/usr/bin/env bash
# The Linux path of docs/setup.md, followed as a newcomer follows it, on a clean Ubuntu 24.04 (nightly.yml's
# linux-from-source). Nexus is never shipped built: each person's AI clones it, builds it and installs it on their own
# machine from that page. So this runs the page's own commands, read out of it, never a copy of them here: when the
# page changes, this runs the new page.
#
#   from-source-linux.sh <checkout>     on the runner: a fresh ubuntu:24.04 container (rootless podman), the checkout
#                                       mounted read-only, this script run inside it as root
#   from-source-linux.sh --inside       inside the container (what the line above runs): make a person with sudo, as a
#                                       fresh machine has, then run the page's steps as that person
#
# What runs, as the person, in one shell:
#   1. Prerequisites and 2. Build: every line of the ```sh blocks under "## Linux", "### 1." and "### 2.", in order.
#      The page's `git clone https://github.com/robotgamedevelopers/nexus.git` clones the mounted checkout instead,
#      so the commit under test is the one built; the line must be on the page (a page without it is refused).
#   then `build/nexus` with no words must exit 2 (a build with no window says so), as step 2 says;
#   3. Set up: `build/nexus-server setup --no-login-item` (a container has no systemd user manager, the page's own
#      fallback), with --binary naming a stand-in for Claude Code: setup only records the harness's path, and a
#      nightly does not install a real harness;
#   5. Check it works: `~/.nexus/server/current/bin/nexus-server status` prints SERVING.
# Each step's failure fails the job by name. Nothing is cached: every run starts from the bare image.
set -euo pipefail

image=docker.io/library/ubuntu:24.04
clone_line='git clone https://github.com/robotgamedevelopers/nexus.git'

if [ "${1:-}" != --inside ]; then
  checkout=${1:?usage: from-source-linux.sh <checkout> | --inside}
  checkout=$(cd "$checkout" && pwd)
  command -v podman >/dev/null || { echo "from-source-linux: no podman on $(hostname -s)" >&2; exit 1; }
  echo "from-source-linux: $image on $(hostname -s), $(podman --version)"
  exec podman run --rm --pull=always --network=host \
    -v "$checkout:/src:ro" \
    "$image" bash /src/.github/from-source-linux.sh --inside
fi

# Inside the container, as root. A fresh Ubuntu machine has a login with sudo; the image has neither.
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq sudo >/dev/null
# Back to a fresh machine's state: no package lists, so the page's own apt lines must fetch them.
rm -rf /var/lib/apt/lists/*
useradd -m -s /bin/bash person
echo 'person ALL=(ALL) NOPASSWD:ALL' > /etc/sudoers.d/person
# The mount is another user's repository; git (which the page installs) refuses to clone one without this.
printf '[safe]\n\tdirectory = *\n' > /home/person/.gitconfig
chown person:person /home/person/.gitconfig

# The page's Linux steps 1 and 2: the ```sh blocks between "### 1." and "### 3." under "## Linux".
steps=$(awk '
  /^## / { linux = ($0 == "## Linux") }
  linux && /^### / { take = ($0 ~ /^### [12]\./) }
  /^```/ { if (inblock) { inblock = 0; next } ; inblock = 1; sh = ($0 == "```sh"); next }
  linux && take && inblock && sh { print }
' /src/docs/setup.md)
if [ -z "$steps" ]; then
  echo "from-source-linux: docs/setup.md has no sh blocks under ## Linux, ### 1. and ### 2." >&2
  exit 1
fi
if ! grep -qxF "$clone_line" <<<"$steps"; then
  echo "from-source-linux: docs/setup.md's Linux build no longer has the line \`$clone_line\`; say here what it clones" >&2
  exit 1
fi
steps=${steps//"$clone_line"/git clone /src nexus}
# apt asks; a person answers yes. The page's own apt lines run as written otherwise.
steps=$(sed "s/sudo apt install /sudo DEBIAN_FRONTEND=noninteractive apt install -y /g" <<<"$steps")

cat > /home/person/steps.sh <<EOF
set -euxo pipefail
cd ~
$steps
EOF
# The page: "Put that `export` line in `~/.profile` too, so the next shell finds the same tools."
grep -m1 "^export PATH=" <<<"$steps" >> /home/person/.profile
cat > /home/person/after.sh <<'EOF'
set -euo pipefail
. ~/.profile
cd ~/nexus
echo "== build/nexus with no words (a build with no window: exit 2)"
set +e
build/nexus
code=$?
set -e
if [ "$code" != 2 ]; then echo "from-source-linux: build/nexus exited $code, the page says 2" >&2; exit 1; fi
echo "== 3. Set up (no systemd user manager here: --no-login-item; a stand-in for Claude Code)"
mkdir -p ~/stand-in
printf '#!/bin/sh\necho "a stand-in for Claude Code (from-source-linux.sh)"\n' > ~/stand-in/claude
chmod +x ~/stand-in/claude
build/nexus-server setup --no-login-item --binary ~/stand-in/claude
echo "== 5. Check it works"
status=$(~/.nexus/server/current/bin/nexus-server status)
echo "$status"
grep -qx SERVING <<<"$status" || { echo "from-source-linux: the server does not say SERVING" >&2; exit 1; }
echo "from-source-linux: the Linux path of docs/setup.md built, set up and served at $(git rev-parse --short HEAD)"
EOF
chown person:person /home/person/steps.sh /home/person/after.sh

echo "== 1. Prerequisites and 2. Build, as docs/setup.md writes them"
sudo -u person -i bash /home/person/steps.sh 2>&1 | sed -u 's/^/  /'
sudo -u person -i bash /home/person/after.sh
