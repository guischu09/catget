# catg

`cat` that also copies what it printed to the X11 clipboard.

## Install

One-liner:

```sh
curl -fsSL https://raw.githubusercontent.com/guischu09/catget/main/install.sh | bash
```

Or from a checkout:

```sh
./install.sh
```

Either way it installs to `~/.local/bin/catg`. Override with `PREFIX=/usr/local/bin ./install.sh`, or `... | PREFIX=/usr/local/bin bash` for the one-liner (will prompt for sudo if the destination isn't writable).

Supported architectures: `amd64`, `arm64` (Linux, X11).

## Usage

```sh
catg [FILE]...
```

Concatenates the files to stdout, like `cat`, and places the combined output on the clipboard. With no file, or with `-`, it reads stdin:

```sh
catg notes.txt
git diff | catg
```

A file that can't be read is reported on stderr and makes the exit status 1, but everything that was read is still copied.

The clipboard owner stays alive in the background until another app takes ownership. Large contents are served with the ICCCM `INCR` protocol, so there is no practical size limit beyond memory.

## Build from source

Requires Docker with buildx.

```sh
./build.sh
```

Produces binaries in `dist/`.

## License

See [LICENSE](LICENSE).
