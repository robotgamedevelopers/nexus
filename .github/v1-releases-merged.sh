#!/usr/bin/env bash
# v2 carries the v1 in use: every v1 release on main is merged into v2 (roadmap row 0.9, t-sp-carries-main).
#
# A v1 release is a tag named vMAJOR.MINOR.PATCH with MAJOR 1 and nothing after the patch number (v1.0.80; the
# releases are cut on main and tagged so, lightweight or annotated). A tag with any suffix (v1.0.81-rc1), of another
# major (v0.2.20, v2.0.0-core.1) or of another shape is not a v1 release and is not read. For every v1 release tag
# whose commit is reachable from MAIN, this fails, by name, when that commit is not an ancestor of HEAD (the checked-out
# v2). A release tag that main does not reach (a branch cut beside it) is not main's, and is listed but not required.
#
# It reads the checkout's own refs: the job's actions/checkout with fetch-depth: 0 (every branch, so origin/main, and
# every tag) is all it needs; it fetches nothing and needs no credential. A shallow checkout, a missing MAIN, or no v1
# release tag on MAIN at all (a checkout without tags would otherwise pass by seeing nothing) is refused by name.
#
#   bash .github/v1-releases-merged.sh [--main REF] [--head REF] [REPO]
#        checks REPO (defaults to .): MAIN defaults to origin/main, HEAD to HEAD; exits 1 naming each release not merged
#   bash .github/v1-releases-merged.sh --selftest
#        builds made-up repositories in a temporary directory (no network) and runs the check on each: a release merged,
#        a release not merged, no tags, tags that are not releases, an annotated release not merged, a release main does
#        not reach, a shallow clone, and a missing main
set -uo pipefail

release_re='^v1\.[0-9]+\.[0-9]+$'

check() {
  local repo=$1 main=$2 head=$3 tags tag commit n=0 missing=0 newest="" beside=""
  if ! git -C "$repo" rev-parse --git-dir > /dev/null 2>&1; then
    echo "::error::v1-releases-merged.sh: $repo is not a git repository"
    return 1
  fi
  if [ "$(git -C "$repo" rev-parse --is-shallow-repository)" = true ]; then
    echo "::error::v1-releases-merged.sh: $repo is a shallow clone, so whether a release is merged cannot be told: check it out with fetch-depth: 0"
    return 1
  fi
  if ! git -C "$repo" rev-parse -q --verify "$main^{commit}" > /dev/null; then
    echo "::error::v1-releases-merged.sh: no $main in $repo: check it out with fetch-depth: 0, which fetches every branch"
    return 1
  fi
  if ! git -C "$repo" rev-parse -q --verify "$head^{commit}" > /dev/null; then
    echo "::error::v1-releases-merged.sh: no $head in $repo"
    return 1
  fi
  tags=$(git -C "$repo" for-each-ref --format='%(refname:strip=2)' 'refs/tags/v1.*' | grep -E "$release_re" | sort -t. -k1,1 -k2,2n -k3,3n)
  while IFS= read -r tag; do
    [ -n "$tag" ] || continue
    commit=$(git -C "$repo" rev-parse "refs/tags/$tag^{commit}") || return 1
    if ! git -C "$repo" merge-base --is-ancestor "$commit" "$main"; then
      beside="$beside $tag"
      continue
    fi
    n=$((n + 1))
    newest=$tag
    if ! git -C "$repo" merge-base --is-ancestor "$commit" "$head"; then
      echo "::error title=v1 release not merged into v2::$tag (${commit:0:12}) is a v1 release on $main, and $head ($(git -C "$repo" rev-parse --short=12 "$head")) has not merged it: merge main through $tag into v2"
      missing=$((missing + 1))
    fi
  done <<EOF
$tags
EOF
  if [ -n "$beside" ]; then
    echo "v1-releases-merged.sh: not on $main, so not required:$beside"
  fi
  if [ "$n" = 0 ]; then
    echo "::error::v1-releases-merged.sh: $main reaches no v1 release tag (v1.N.N): the checkout has no tags (fetch-depth: 0 fetches them), or the tags are not named as releases"
    return 1
  fi
  if [ "$missing" != 0 ]; then
    echo "v1-releases-merged.sh: $missing of the $n v1 releases on $main are not merged into $head"
    return 1
  fi
  echo "v1-releases-merged.sh: $head ($(git -C "$repo" rev-parse --short=12 "$head")) has merged every v1 release on $main: $n releases, the newest $newest"
}

selftest() {
  local tmp bad=0 out case want r
  tmp=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/v1-releases-merged.XXXXXX") || return 1
  # removed at the end, and at exit should a step stop the script (a global: the trap runs outside this function)
  v1rm_tmp=$tmp
  trap '[ -z "${v1rm_tmp:-}" ] || rm -rf "$v1rm_tmp"' EXIT
  # No user or system git configuration, and fixed names and times: the same repositories on every machine.
  export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_AUTHOR_NAME=planted GIT_AUTHOR_EMAIL=planted@example.invalid \
    GIT_COMMITTER_NAME=planted GIT_COMMITTER_EMAIL=planted@example.invalid \
    GIT_AUTHOR_DATE='2026-01-01T00:00:00Z' GIT_COMMITTER_DATE='2026-01-01T00:00:00Z'
  # A made-up origin: main with v1.0.1 and v1.0.2, and v2 cut from it that merges main through v1.0.2.
  plant() {  # dir
    local d=$1
    git init -q -b main "$d" && cd "$d" \
      && echo one > one.txt && git add one.txt && git commit -q -m one && git tag v1.0.1 \
      && git checkout -q -b v2 && echo v2 > v2.txt && git add v2.txt && git commit -q -m v2 \
      && git checkout -q main && echo two > two.txt && git add two.txt && git commit -q -m two && git tag v1.0.2 \
      && git checkout -q v2 && git merge -q --no-edit main && git update-ref refs/remotes/origin/main main
  }
  # case|what its run must print (a refusal's message, or the pass line)|pass or fail
  while IFS='|' read -r case want r; do
    rm -rf "$tmp/repo" "$tmp/shallow"
    (plant "$tmp/repo") > /dev/null 2>&1 || { echo "::error title=v1-releases-merged self-test::could not plant $case"; bad=1; continue; }
    (
      cd "$tmp/repo" || exit 1
      ex() { echo "$1" > "$1.txt" && git add "$1.txt" && git commit -q -m "$1"; }
      case $case in
        merged) ;;
        not-merged) git checkout -q main && ex three && git tag v1.0.3 && git checkout -q v2 ;;
        no-tags) git tag -d v1.0.1 v1.0.2 ;;
        not-releases)
          git checkout -q main && ex three && git tag v1.0.3-rc1 && git tag v2.0.0-core.1 && git tag v0.2.21 \
            && git tag v1.0 && git tag nightly && git tag v1.0.x && git checkout -q v2 ;;
        annotated-not-merged) git checkout -q main && ex three && git tag -a -m release v1.0.3 && git checkout -q v2 ;;
        beside-main) git checkout -q -b hotfix v1.0.1 && ex hotfix && git tag v1.0.9 && git checkout -q v2 ;;
        two-not-merged)
          git checkout -q main && ex three && git tag v1.0.3 && ex four && git tag v1.0.10 && git checkout -q v2 ;;
        shallow) ;;
        no-main) ;;
      esac
      git update-ref refs/remotes/origin/main main 2> /dev/null || true
      [ "$case" != no-main ] || git update-ref -d refs/remotes/origin/main
    ) > /dev/null 2>&1
    target=$tmp/repo
    if [ "$case" = shallow ]; then
      git clone -q --depth 1 --branch v2 "file://$tmp/repo" "$tmp/shallow" > /dev/null 2>&1
      target=$tmp/shallow
    fi
    if out=$(check "$target" origin/main v2 2>&1); then got=pass; else got=fail; fi
    if [ "$got" != "$r" ]; then
      echo "::error title=v1-releases-merged self-test::the $case case should $r and did not"; echo "$out"; bad=1
    elif ! printf '%s\n' "$out" | grep -qF -- "$want"; then
      echo "::error title=v1-releases-merged self-test::the $case case did $r, but not with '$want'"; echo "$out"; bad=1
    else
      echo "v1-releases-merged.sh, $case: $([ "$r" = pass ] && echo passes || echo fails), as planted ($want)"
    fi
  done <<'CASES'
merged|has merged every v1 release on origin/main: 2 releases, the newest v1.0.2|pass
not-merged|v1.0.3 (|fail
annotated-not-merged|v1.0.3 (|fail
two-not-merged|2 of the 4 v1 releases on origin/main are not merged|fail
no-tags|reaches no v1 release tag|fail
not-releases|2 releases, the newest v1.0.2|pass
beside-main|not on origin/main, so not required: v1.0.9|pass
shallow|is a shallow clone|fail
no-main|no origin/main in|fail
CASES
  # The not-merged cases name only what is missing: v1.0.2 is merged, so it is never named.
  rm -rf "$tmp/repo"
  (plant "$tmp/repo" && cd "$tmp/repo" && git checkout -q main && echo three > three.txt && git add three.txt \
    && git commit -q -m three && git tag v1.0.3 && git update-ref refs/remotes/origin/main main) > /dev/null 2>&1
  out=$(check "$tmp/repo" origin/main v2 2>&1)
  if printf '%s\n' "$out" | grep -q 'v1\.0\.[12] ('; then
    echo "::error title=v1-releases-merged self-test::a merged release was named as not merged"; echo "$out"; bad=1
  else
    echo "v1-releases-merged.sh, names only the missing: v1.0.3 alone, as planted"
  fi
  rm -rf "$tmp"
  return "$bad"
}

main_ref=origin/main head_ref=HEAD
case "${1-}" in
  --selftest) selftest; exit ;;
esac
while [ $# -gt 0 ]; do
  case $1 in
    --main) main_ref=${2:?--main takes a ref}; shift 2 ;;
    --head) head_ref=${2:?--head takes a ref}; shift 2 ;;
    -*) echo "usage: bash .github/v1-releases-merged.sh [--main REF] [--head REF] [REPO] | --selftest" >&2; exit 2 ;;
    *) break ;;
  esac
done
check "${1:-.}" "$main_ref" "$head_ref"
