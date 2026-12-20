"""Remove issue comments and issue bodies that tell readers to download and run code."""

import json
import os
import re
import sys
import urllib.error
import urllib.request
from collections.abc import Callable
from typing import Any

TRUSTED_ASSOCIATIONS = frozenset({"OWNER", "MEMBER", "COLLABORATOR"})
ISSUE_NOTE = "This issue was closed automatically because its description contained instructions to download and run code."
IEX_RE = re.compile(r"\b(?:iex|invoke-expression)\b", re.IGNORECASE)
DOWNLOAD_RE = re.compile(r"\b(?:irm|iwr|invoke-restmethod|invoke-webrequest|downloadstring|net\.webclient)\b",
                         re.IGNORECASE)
POWERSHELL_ENCODED_RE = re.compile(
    r"\b(?:powershell(?:\.exe)?|pwsh(?:\.exe)?)\b[^\r\n;|&]*?(?<![\w-])-(?:e|enc|encodedcommand)(?![\w-])",
    re.IGNORECASE)
MSHTA_ADDRESS_RE = re.compile(r"\bmshta(?:\.exe)?\b[^\r\n;|&]*?(?:[a-z][a-z0-9+.-]*://|javascript:|vbscript:)\S+",
                              re.IGNORECASE)
CURL_PIPE_SHELL_RE = re.compile(
    r"\b(?:curl|wget)\b[^;\r\n|]*\|\s*(?:(?:sudo|env)\s+(?:-\S+\s+)*)*(?:/\S*/)?(?:sh|bash|zsh)\b",
    re.IGNORECASE)
CERTUTIL_URLCACHE_RE = re.compile(r"\bcertutil(?:\.exe)?\b[^\r\n;|&]*?[-/]urlcache\b", re.IGNORECASE)
BITSADMIN_TRANSFER_RE = re.compile(r"\bbitsadmin(?:\.exe)?\b[^\r\n;|&]*?[-/]transfer\b", re.IGNORECASE)
RUNDLL32_ADDRESS_RE = re.compile(r"\brundll32(?:\.exe)?\b[^\r\n;|&]*?[a-z][a-z0-9+.-]*://\S+", re.IGNORECASE)
RULES: tuple[tuple[str, Callable[[str], bool]], ...] = (
    ("powershell_iex_download", lambda t: bool(IEX_RE.search(t) and DOWNLOAD_RE.search(t))),
    ("powershell_encoded_command", lambda t: bool(POWERSHELL_ENCODED_RE.search(t))),
    ("mshta_address", lambda t: bool(MSHTA_ADDRESS_RE.search(t))),
    ("curl_wget_pipe_shell", lambda t: bool(CURL_PIPE_SHELL_RE.search(t))),
    ("certutil_urlcache", lambda t: bool(CERTUTIL_URLCACHE_RE.search(t))),
    ("bitsadmin_transfer", lambda t: bool(BITSADMIN_TRANSFER_RE.search(t))),
    ("rundll32_address", lambda t: bool(RUNDLL32_ADDRESS_RE.search(t))),
)

_STRING = r'''(?:"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')'''
_STRINGS_RE = re.compile(_STRING)
_FORMAT_RE = re.compile(rf"(?P<fmt>{_STRING})\s*-f\s*(?P<args>(?:{_STRING}\s*,?\s*)+)", re.IGNORECASE)


def _expand_formats(text: str) -> str:
    def expand(match: re.Match[str]) -> str:
        fmt = match.group("fmt")[1:-1]
        args = [item.group(0)[1:-1] for item in _STRINGS_RE.finditer(match.group("args"))]

        def replace(item: re.Match[str]) -> str:
            index = int(item.group(1))
            return args[index] if index < len(args) else item.group(0)

        return f'"{re.sub(r"\{(\d+)[^}]*\}", replace, fmt)}"'

    for _ in range(5):
        updated = _FORMAT_RE.sub(expand, text)
        if updated == text:
            return text
        text = updated
    return text


def _normalize(text: str) -> str:
    text = re.sub(r"[`\\]\r?\n", " ", text)
    text = text.replace("`", "")
    while True:
        joined = re.sub(r"""["']\s*\+\s*["']""", "", text)
        if joined == text:
            break
        text = joined
    return _expand_formats(text)


def match_rules(body: str) -> list[str]:
    text = _normalize(body)
    return [name for name, matches in RULES if matches(text)]
class ApiError(RuntimeError):
    pass
class GitHubApi:
    def __init__(self, token: str, repository: str, base_url: str = "https://api.github.com") -> None:
        self._token = token
        self._repository = repository
        self._base_url = base_url.rstrip("/")

    def _request(self, method: str, path: str, payload: dict[str, object] | None = None) -> None:
        headers = {
            "Accept": "application/vnd.github+json",
            "Authorization": f"Bearer {self._token}",
            "X-GitHub-Api-Version": "2022-11-28",
            "User-Agent": "comment-guard",
        }
        data: bytes | None = None
        if payload is not None:
            headers["Content-Type"] = "application/json"
            data = json.dumps(payload).encode("utf-8")
        request = urllib.request.Request(self._base_url + path, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=15) as response:
                response.read()
        except urllib.error.HTTPError as error:
            raise ApiError(f"{method} {path} failed with HTTP {error.code}") from None
        except urllib.error.URLError as error:
            raise ApiError(f"{method} {path} failed: {error.reason}") from None

    def delete_comment(self, comment_id: int) -> None:
        self._request("DELETE", f"/repos/{self._repository}/issues/comments/{comment_id}")
    def update_issue(self, number: int, **fields: object) -> None:
        self._request("PATCH", f"/repos/{self._repository}/issues/{number}", fields)


def _is_skipped(author: str, association: str, is_bot: bool) -> bool:
    return association.upper() in TRUSTED_ASSOCIATIONS or is_bot or author.lower().endswith("[bot]")


def handle_event(payload: dict[str, Any], api: Any, log: Callable[[str], None] = print) -> None:
    action = payload.get("action")
    if "comment" in payload:
        if action not in {"created", "edited"}:
            raise ValueError("unexpected issue_comment action")
        comment, issue = payload["comment"], payload["issue"]
        user = comment["user"]
        kind, number, target = "issue_comment", int(issue["number"]), int(comment["id"])
        author, association = str(user.get("login") or ""), str(comment.get("author_association") or "")
        is_bot = str(user.get("type") or "").lower() == "bot"
        body = str(comment.get("body") or "")
    elif "issue" in payload:
        if action not in {"opened", "edited"}:
            raise ValueError("unexpected issues action")
        issue = payload["issue"]
        user = issue["user"]
        kind, number, target = "issues", int(issue["number"]), int(issue["number"])
        author, association = str(user.get("login") or ""), str(issue.get("author_association") or "")
        is_bot = str(user.get("type") or "").lower() == "bot"
        body = str(issue.get("body") or "")
    else:
        raise ValueError("unsupported event payload")
    if _is_skipped(author, association, is_bot):
        return
    matched = match_rules(body)
    if not matched:
        return
    rule = ",".join(matched)
    if kind == "issue_comment":
        api.delete_comment(target)
    else:
        api.update_issue(number, body=ISSUE_NOTE, state="closed", state_reason="not_planned")
    log(f"event={kind} author={author} number={target} rule={rule}")


def main() -> int:
    try:
        with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as handle:
            payload = json.load(handle)
        if not isinstance(payload, dict):
            raise TypeError("event payload is not an object")
        token = os.environ["GITHUB_TOKEN"]
        repository = os.environ["GITHUB_REPOSITORY"]
        if not token or not repository:
            raise ValueError("missing GitHub token or repository")
        handle_event(payload, GitHubApi(token, repository))
    except (KeyError, OSError, TypeError, ValueError, ApiError) as error:
        print(f"comment-guard: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
