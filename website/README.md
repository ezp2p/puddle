# website

The source of [www.ezp2p.org](https://www.ezp2p.org): a short introduction to Puddle, Pond and Levee, and the wiki for
all of them.

- `src/`: the Jekyll site. `index.html`, `puddle.md`, `pond.md` and `levee.md` are the top pages; `src/wiki/<program>/`
  is the wiki, one folder per program (see `src/wiki/index.md` for how to add a page).
- `.github/workflows/pages.yml` builds `src/` on every pull request and publishes it on every push to `dev`.
- The wiki's Contributing page is made from [`CONTRIBUTING.md`](../CONTRIBUTING.md) at the root: edit that file.

## Preview locally

With Python 3, from the root of the repository:

```sh
pip install "git+https://github.com/lanyonssg/lanyon@0.0.6"
website/scripts/sync-contributing.py
lanyon -i website/src -o site
python3 -m http.server -d site 4000
```

Then open http://localhost:4000.
