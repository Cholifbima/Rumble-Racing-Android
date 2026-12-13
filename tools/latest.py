# latest.py OUT: the newest release of the public repository, in the fields the app reads (android_update.inl, kLatest).
# Run after "gh release create"; commit OUT (toolchain/public/latest.json) and push it. Needs no login.
import json, sys, urllib.request
API = "https://api.github.com/repos/Cholifbima/Rumble-Racing-Android/releases/latest"
r = json.load(urllib.request.urlopen(urllib.request.Request(API, headers={"User-Agent": "RumbleRacingAndroid"})))
apk = [a for a in r["assets"] if a["name"].endswith(".apk")]
assert apk and apk[0]["digest"].startswith("sha256:"), "no APK with a digest"
keep = lambda o, *k: {n: o[n] for n in k}
out = [{"upload_url": r["upload_url"], **keep(r, "html_url", "tag_name", "name", "draft", "prerelease"),
        "assets": [keep(a, "name", "size", "digest", "browser_download_url") for a in apk]}]
open(sys.argv[1], "w", encoding="utf-8", newline="\n").write(json.dumps(out, indent=1) + "\n")
print(r["tag_name"], apk[0]["size"], apk[0]["digest"])
