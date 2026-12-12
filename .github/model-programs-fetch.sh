#!/usr/bin/env bash
# The model programs this run's build job uploaded (artifact model-programs, .github/workflows/models.yml), put at
# <dest>/model-programs.tar.zst for a model job: fetched once per host and shared by the host's runners, with a fetch
# that stalls given up and made again.
#
#   GH_TOKEN=<token with actions: read> bash .github/model-programs-fetch.sh <dest> <cache-dir>
#
# On 2026-12-01 actions/download-artifact, which has no limit of its own, took 110 to 112 s for three model jobs of one
# run on hetzner2 (run 46699988895) and a model job's whole 2 minutes on PR #539, where most fetches took 4 to 17 s:
# the jobs were cancelled before a test ran. Every slice of a run fetched the same pack at once, up to six of them on
# one host (hetzner2 has six nexus runners, vision five). So:
# - The host's runners share a cache (<cache-dir>, outside the workspaces): the first job of a run on the host fetches
#   the pack under a lock, keyed by the artifact's id (one per upload, so a re-run's new pack is fetched anew), and the
#   others on that host wait for it and copy it. Entries older than a day are removed.
# - Each fetch gives up when it moves under 1 MB/s for 10 s or passes 30 s in all (the pack is 33 MB), and the next try
#   starts at once; three tries. Each try that stalls says so and how long it ran; the last failing ends the job.
# Reads GITHUB_API_URL, GITHUB_REPOSITORY and GITHUB_RUN_ID, as a job has them.
set -euo pipefail
dest=$1
cache=$2
: "${GH_TOKEN:?GH_TOKEN is not set: the job passes github.token, which needs actions: read}"
api=${GITHUB_API_URL:-https://api.github.com}
repo=${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is not set}
run=${GITHUB_RUN_ID:?GITHUB_RUN_ID is not set}
mkdir -p "$dest" "$cache"
auth=(-H "Authorization: Bearer $GH_TOKEN" -H "Accept: application/vnd.github+json")

# The newest model-programs of this run (a re-run's build job uploads it again): its id and download address.
list=$(curl -fsS --max-time 20 --retry 2 "${auth[@]}" "$api/repos/$repo/actions/runs/$run/artifacts?name=model-programs&per_page=100") || {
  echo "::error::could not list this run's artifacts ($api/repos/$repo/actions/runs/$run/artifacts): does the job's token have actions: read?"
  exit 1
}
read -r id url < <(printf '%s' "$list" | jq -r '[.artifacts[] | select(.name == "model-programs" and (.expired | not))] | sort_by(.created_at) | last | "\(.id // "") \(.archive_download_url // "")"')
if [ -z "$id" ] || [ -z "$url" ]; then
  echo "::error::this run (${run}) has no model-programs artifact: the build job uploads it before any model job starts"
  exit 1
fi

pack="$cache/$id.tar.zst"
started=$(date +%s)
exec 9> "$cache/$id.lock"
flock 9
if [ -s "$pack" ]; then
  echo "model-programs $id from this host's cache (waited $(( $(date +%s) - started )) s for it)"
else
  find "$cache" -maxdepth 1 -type f -mmin +1440 -delete
  zip="$cache/$id.zip.$$"
  trap 'rm -f "${zip:-}" "${pack:-}.$$"' EXIT
  fetched=""
  for try in 1 2 3; do
    start=$(date +%s)
    # -L follows the redirect to the storage host; curl sends the Authorization header to the API's host alone.
    if curl -fsSL --max-time 30 --speed-limit 1000000 --speed-time 10 "${auth[@]}" -o "$zip" "$url"; then
      echo "model-programs $id fetched in $(( $(date +%s) - start )) s (try $try, $(( $(wc -c < "$zip") / 1048576 )) MB)"
      fetched=yes
      break
    else
      rc=$?
      echo "::warning::model-programs fetch try $try gave up after $(( $(date +%s) - start )) s (curl exit $rc; 28 is a stall under 1 MB/s for 10 s, or past 30 s)"
    fi
  done
  if [ -z "$fetched" ]; then
    rm -f "$zip"
    echo "::error::model-programs could not be fetched in three tries (each given up on a stall); this job's tests cannot run without the programs"
    exit 1
  fi
  unzip -p "$zip" model-programs.tar.zst > "$pack.$$"
  rm -f "$zip"
  mv "$pack.$$" "$pack"
fi
flock -u 9
cp "$pack" "$dest/model-programs.tar.zst"
