#!/usr/bin/env bash
# Locate working Java and the pinned tla2tools.jar (sha256 in .github/tla2tools.sha256) on a Linux fleet runner,
# exporting JAVA, TLA2TOOLS_JAR, and PATH (via GITHUB_ENV / GITHUB_PATH when present, and stdout exports for eval).
set -euo pipefail

java=""
for c in "$(command -v java || true)" "$HOME/sdk/bin/java" /opt/nova/sdk/bin/java /usr/bin/java; do
  if [ -n "$c" ] && [ -x "$c" ] && "$c" -version >/dev/null 2>&1; then
    java=$c
    break
  fi
done
if [ -z "$java" ]; then
  echo "::error::no working java on $(hostname -s) (looked on PATH, at \$HOME/sdk/bin/java, /opt/nova/sdk/bin/java and /usr/bin/java): install a JDK 21 on this runner's machine through the fleet play, then re-run" >&2
  exit 1
fi
"$java" -version >&2

jar=""
for c in "$HOME/sdk/tla/tla2tools.jar" /opt/tla/tla2tools.jar /opt/nova/sdk/tla/tla2tools.jar; do
  if [ -f "$c" ]; then
    jar=$c
    break
  fi
done
if [ -z "$jar" ]; then
  echo "::error::no TLC jar on $(hostname -s) (looked at \$HOME/sdk/tla/tla2tools.jar, /opt/tla/tla2tools.jar and /opt/nova/sdk/tla/tla2tools.jar): place tla2tools.jar v1.7.4 there (sha256 in .github/tla2tools.sha256), then re-run" >&2
  exit 1
fi

want=$(cut -d' ' -f1 .github/tla2tools.sha256)
have=$(sha256sum "$jar" | cut -d' ' -f1)
if [ "$want" != "$have" ]; then
  echo "::error::$jar on $(hostname -s) is not the pinned tla2tools.jar v1.7.4 (sha256 $have, want $want): replace it with the pinned jar, then re-run" >&2
  exit 1
fi

java_bin=$(dirname "$java")
if [ -n "${GITHUB_ENV:-}" ]; then
  echo "JAVA=$java" >> "$GITHUB_ENV"
  echo "TLA2TOOLS_JAR=$jar" >> "$GITHUB_ENV"
fi
if [ -n "${GITHUB_PATH:-}" ]; then
  echo "$java_bin" >> "$GITHUB_PATH"
fi
printf 'export JAVA=%q\nexport TLA2TOOLS_JAR=%q\nexport PATH=%q\n' "$java" "$jar" "$java_bin:$PATH"
