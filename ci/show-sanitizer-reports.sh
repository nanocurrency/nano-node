#!/bin/bash
set -euo pipefail

issue_reported=false

shopt -s nullglob
for report in ./sanitizer_report*; do
    echo "::group::Report: ${report#./}"
    cat "$report"
    echo "::endgroup::"
    issue_reported=true
done

if [[ -n ${GITHUB_OUTPUT:-} ]]; then
    echo "issue_reported=${issue_reported}" >> "$GITHUB_OUTPUT"
fi

if [[ $issue_reported == true ]]; then
    echo "::error::Issues were reported in the sanitizer report."
    exit 1
fi
echo "No sanitizer reports found."
