#!/usr/bin/env bash
# Share the Java and TLC selection between PR lanes and their warm builds.
set -euo pipefail
export PATH="$HOME/sdk/bin:/opt/nova/sdk/bin:$PATH"
java -version
echo "JAVA=$(command -v java)" >> "$GITHUB_ENV"
dirname "$(command -v java)" >> "$GITHUB_PATH"
jar="$HOME/sdk/tla/tla2tools.jar"
if [[ ! -f "$jar" ]]; then jar=/opt/nova/sdk/tla/tla2tools.jar; fi
if [[ ! -f "$jar" ]]; then jar=/opt/tla/tla2tools.jar; fi
echo "$(cut -d' ' -f1 .github/tla2tools.sha256)  $jar" | sha256sum -c -
echo "TLA2TOOLS_JAR=$jar" >> "$GITHUB_ENV"
