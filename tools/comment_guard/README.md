# Comment guard

`.github/workflows/comment-guard.yml` runs `comment_guard.py` on `issue_comment` (created, edited) and
`issues` (opened, edited). It skips `OWNER`, `MEMBER` and `COLLABORATOR` authors and bots. A matching
comment is deleted through the GitHub API; a matching issue body is replaced with a short note and the
issue is closed as not planned, keeping its title. Logs hold only the event kind, author login, comment
or issue number and rule name, never the text.

The checker uses only the Python 3 standard library. Rules are readable regular expressions near the
top of `comment_guard.py`, collected in `RULES`; before matching, backticks are removed, quoted string
concatenation is joined and PowerShell `-f` format strings are expanded. To add a pattern, add a named
regular expression and `RULES` entry, add matching and (if noisy) innocent samples to
`test_comment_guard.py`, and run `python3 -B -m unittest discover -s tools/comment_guard -p 'test_*.py'`.
