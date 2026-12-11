"""theiphonewiki key lookup — auxiliary command, never auto-trusted.

Fetches RootFilesystemKey / RootFilesystemIV from theiphonewiki's MediaWiki API
for the requested device/version/build. Per project policy these values are
treated as *candidate* parameters: they must still be validated by
fwprep.decrypt.quick_check against the actual IPSW before any trust is placed
in them. (Status during the 2026-12-11 session: theiphonewiki answered HTTP 504
on every route, so this command could not be exercised end-to-end.)
"""

import json
import re
import urllib.parse
import urllib.request

WIKI_API = "https://www.theiphonewiki.com/w/api.php"
USER_AGENT = "idroid-legacy-fwprep/0.7 (firmware key lookup)"

_KEY_RE = re.compile(
    r"(RootFilesystemKey|RootFSKey|RootFilesystemIV|RootFSIV)\s*=\s*([0-9a-fA-F]{32,64})"
)


def _get(params, timeout=30):
    url = WIKI_API + "?" + urllib.parse.urlencode(params)
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def search_page(identifier, build):
    j = _get({
        "action": "query", "list": "search",
        "srsearch": "%s %s" % (identifier, build),
        "format": "json", "srlimit": 10,
    })
    titles = [r["title"] for r in j.get("query", {}).get("search", [])]
    for t in titles:
        tl = t.lower().replace(" ", "_")
        if build.lower() in tl and identifier.lower() in tl:
            return t
    return titles[0] if titles else None


def fetch_key(identifier, build):
    """Returns (page_title, {name: hexvalue}) or raises with a clear reason."""
    title = search_page(identifier, build)
    if not title:
        return None, {}
    j = _get({"action": "parse", "page": title, "prop": "wikitext", "format": "json"})
    text = (j.get("parse", {}).get("wikitext") or {}).get("*", "")
    found = {}
    for m in _KEY_RE.finditer(text):
        found[m.group(1)] = m.group(2).lower()
    return title, found
