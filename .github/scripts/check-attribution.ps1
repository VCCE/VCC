param(
    [string]$Base,
    [string]$Head
)

$ErrorActionPreference = 'Stop'
$failed = $false

$commits = @(git rev-list "$Base..$Head")

if ($LASTEXITCODE -ne 0) {
    throw "Unable to retrieve commit list"
}

foreach ($commit in $commits) {
    $author = git show -s --format='%an <%ae>' $commit
    $message = git show -s --format='%B' $commit

    $violations = @()

    if ($author -match '(?i)claude|anthropic') {
        $violations += "Author: $author"
    }

    foreach ($line in $message) {
        if ($line -match '(?i)^Co-authored-by:\s*.*(claude|anthropic)') {
            $violations += "Co-author: $line"
        }
    }

    if ($violations.Count -gt 0) {
        $failed = $true
        Write-Host "Rejected commit: $commit"
        $violations | ForEach-Object { Write-Host "  $_" }
    }
}

if ($failed) {
    Write-Error "AI authorship attribution is prohibited."
    exit 1
}

Write-Host "Commit attribution check passed."
