# Where Skadi's network comes from

The network `net/skadi-1.bin` contains nothing that Stockfish or any other engine has calculated. Every position in the
training data comes from a game that Hel, the development engine, played against itself. Every score is from Hel's own search,
and every result is how the game ended. The network was trained with **bullet** (Jamie Whiting, MIT), and Skadi runs it with its
own code (`src/nnue.cpp`).

## Shape

(768 -> 512) x 2 -> 16 -> 32 -> 1 with 16 output buckets: eight by the number of pieces, each with and without a queen on the
board. The input is mirrored, so that the own king always stands on files a to d. The details are in `include/skadi/nnue.hpp`.
In Hel the network is called hel_n17_k8.

## The chain of teachers

A network needs a first teacher. This is the whole chain, including the steps that are not part of Skadi.

| Step | Data | Played and scored by | Trained on it |
|---|---|---|---|
| before | 40,000 positions from games, scored by **Stockfish** | | PGN40K, a set of weights for Hel's classical evaluation |
| before | 6 million positions from Hel's games, only the results of the games | Hel with PGN40K | Self Eval: started again from weights set by hand |
| before | 14 million positions, only the results of the games | Hel with Self Eval and PGN40K | SelfEval2 |
| 0 | 146 million | Hel with SelfEval2 | the first network |
| 1 | 139 million | the first network | the second network |
| **2** | 138 million | the second network | later networks **and Skadi's** |
| **3** | 279 million | networks | later networks **and Skadi's** |
| **4** | 332 million | networks | later networks **and Skadi's** |
| **5** | 57 million | networks | later networks **and Skadi's** |
| **6** | 82 million | networks | **Skadi's** |

The list of terms in the classical evaluation was modelled on Stockfish 11, and some formulas were close to it. It is not part of Skadi.

Three things keep the early steps out of Skadi's network:

1. **No data.** The network is trained on steps 2 to 6. No position that the classical evaluation played or scored is in it.
2. **No weights.** Every network was trained from random starting weights, never from an older network.
3. **Scores from search.** Every target is a search of about 8,000 nodes, mixed with the result of the game. That corrects
   what the previous network got wrong.

The games begin at the start position with four to eight random moves and use no opening book.

Two experiments used start positions from games against other engines. They are not in the data of Skadi's network.

## The file

A 64-byte header and then the weights, little-endian. The layout is described in `src/nnue.cpp`. The header begins with
`HELNNUE1`, since the format comes from Hel.
