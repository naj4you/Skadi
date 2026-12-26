# Skadi

<p align="center"><img src="docs/images/skadi_social_preview.jpg" width="640" alt="Skadi, the winter goddess, crowns a chess king"></p>

Skadi is a free UCI chess engine written in C++ by Jan Nyström, Sweden. It evaluates positions with its own small neural network,
trained only on games that its development engine, Hel, has played against itself. The network is built into the program, so one
file is all you need.

Skadi is an engine, not a complete chess program. Use it in a graphical interface that supports UCI, such as Cute Chess or Arena. My
own interface, Blacksheep Chess Studio, is planned for release shortly after Skadi 1.0.

## Strength

CCRL has tested Skadi 1.0.1 at blitz (2 minutes plus 1 second) and rated it **3559 ±21** after 480 games against 15 engines
(December 2026).

In my own matches Skadi 1.0 plays at about the level of Stockfish 11: 161 wins, 700 draws and 139 losses in 1,000 games at the
same time control, with one thread each and a balanced opening book. Skadi 1.1.0 scored +12 Elo against 1.0.1 in 1,000 games with
a balanced opening book and +27 Elo in 1,000 games with an unbalanced one, at 60 seconds plus 0.6 seconds.

## Where it comes from

Skadi was born from Hel, which began as Genesis, a program of its own. In its early lab versions, Hel used Stockfish 11 as a model
for ideas, and some parts came to follow Stockfish closely. Those parts were replaced one at a time by designs of my own, and every
replacement was tested. Skadi's source has been checked against eight versions of Stockfish, and I
know of no Stockfish code in it. No Stockfish data was used to train its network.

The whole story, the credits for ideas and an open list of what Skadi has in common with other engines are in
[docs/HISTORY_AND_CREDITS.md](docs/HISTORY_AND_CREDITS.md). See also [where the network comes from](docs/NETWORK.md), [the comparison
with other engines](docs/SIMILARITY.md) and [about the names](docs/NAMES.md).

Skadi is developed with the help of Claude (Anthropic), an AI assistant, which wrote much of the code. The first versions were made
with the help of ChatGPT (OpenAI). I set the direction, make the decisions and run the matches.

## UCI options

| Option | Default | Meaning |
|---|---|---|
| Hash | 128 | size of the hash table in MB |
| Threads | 1 | number of search threads |
| Move Overhead | 100 | milliseconds kept on every move for delays in the interface |
| MultiPV | 1 | number of lines to show |
| Ponder | false | the interface may let the engine think on the opponent's time |
| Clear Hash | | empties the hash table |

When it starts, Skadi computes its endgame tables in memory. That takes one to two seconds, but it
happens in the background, so Skadi can start thinking at once.

Outside UCI there are a few commands for testing: `bench`, `eval`, `d` and `go perft N`.

## Download

Ready-made programs are under **Releases** on this page:

| File | For |
|---|---|
| `Skadi_1.1.0_x64.exe` (Windows), `Skadi_1.1.0_linux_x64` (Linux) | every 64-bit PC since about 2009 |
| `Skadi_1.1.0_x64_avx2.exe` (Windows), `Skadi_1.1.0_linux_x64_avx2` (Linux) | processors with AVX2, about 2013 and later; a little faster |
| `Skadi_1.1.0_linux_arm64` | 64-bit ARM: Android phones and tablets, Raspberry Pi 3 and later, ARM servers |

All of them play exactly the same moves. On a PC, if you are not sure, take the first one. On Linux, make the file
executable with `chmod +x` before you start it.

The ARM program is linked statically (musl), so it needs nothing else on the device. On Android it can be added as an
engine in chess apps that accept UCI engine files.

## Building

You need CMake 3.20 or newer and a C++20 compiler.

**Windows:** install [MSYS2](https://www.msys2.org) with the packages `mingw-w64-ucrt-x86_64-gcc`, `mingw-w64-ucrt-x86_64-cmake` and
`mingw-w64-ucrt-x86_64-ninja`, then run `build_windows.bat`. It builds and tests both variants and puts them in the same folder.

**Linux:**

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build
    ctest --test-dir build

The program runs on every 64-bit PC since about 2009, and uses AVX2 when the processor has it. The same commands build it on
64-bit ARM, where it uses NEON.

`bench 12` should report **651956** nodes. This number is for the C++ library of GCC, which MSYS2 also uses. With another library the
order of equal root moves can differ, and then the number differs too.

## Credits

The ideas in Skadi come from many people. The most important sources are Caissa by Michał Witanowski (correction history, root
singular test), bullet by Jamie Whiting (network training), Yu Nasu (NNUE) and the Chess Programming Wiki. The full table is in
[docs/HISTORY_AND_CREDITS.md](docs/HISTORY_AND_CREDITS.md).

The pictures of Skadi were made with ChatGPT (OpenAI) from my descriptions.

## License

MIT, see [LICENSE](LICENSE).
