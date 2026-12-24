# Comment guard

A GitHub workflow (`.github/workflows/comment-guard.yml`) that removes harmful comments and issues. When someone outside the team posts or edits one that matches a rule, a comment is deleted, and an issue has its text replaced with a short note and is closed. The workflow's log records who and which rule, never the text.

The rules are regular expressions in `RULES` at the top of `comment_guard.py`. When you add one, add a sample it should catch to `test_comment_guard.py`, and an innocent one if it might catch too much. Then run:

```sh
python3 -B -m unittest discover -s tools/comment_guard -p 'test_*.py'
```
