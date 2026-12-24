# Skadi History and Credits

## Where Skadi comes from

Skadi is a UCI chess engine written in C++. It was born from **Hel**, my development engine, which continues as its
lab. Hel itself began as **Genesis**, a program of its own. Genesis 0.1 was a small engine of about a thousand lines
with a plain alpha-beta search that only counted material. It was written from scratch, not from the source of another
engine. About half of Skadi's board code still comes from it.

In its early lab versions, Hel used Stockfish 11 as a model for ideas, and its source was read. Some parts of Hel came
to follow Stockfish closely, in a few cases step by step and with the same formulas. How that happened is told under
"Why it took several checks" below. In November 2026 I decided that everything of that kind had to go. I replaced
those parts one at a time with designs of my own, some of them built on the ideas credited below.

The aim was never to make the new parts play like the old ones. The aim was to replace them without losing too much
strength. My rule was that a new part could cost at most about 10 Elo in a match, usually of 500 to 1,000 games, and
it should not lead to more serious mistakes. I was prepared to lose a little strength if that was the price for code
of my own. A few basic routines were different, such as the tables of where the pieces can move. There is only one
right answer there, so the new code had to give the same answer as the old, only in another way.

The early versions of Genesis and Hel were never released or given to anyone else.

My requirement for Skadi is **no Stockfish code and no Stockfish data**, and no routine built in Stockfish's form
where the idea can be written in another way. Some general ideas have only one natural form. I kept those, and the
ones I know of are listed under "Shared ideas, explained" below. Today Stockfish is only an opponent in test matches
and a yardstick, and I have never used those games as training data.

I compared the exact source of Skadi with Stockfish 5, 8, 9, 10, 11, 13, 16 and 19, both for copied text and for
shared form (the same thresholds, depth formulas and order of steps), and rewrote the parts that shared form. The
result is under "How similar is Skadi to Stockfish?" below. The text comparison tool, `tools/compare_stockfish.py`,
and a report, [SIMILARITY.md](SIMILARITY.md), are included in this repository, so that anyone can repeat the check.

## A note on the version numbers

The numbers in this document do not always grow with time. The early versions had long numbers with several parts and names
added to them. That became too complicated, so I changed the numbering twice and started again from a low number. So Hel
0.2.9.1.5 is much older than Hel 0.1.0. This is the order, with the oldest first:

| Numbers | Name |
|---|---|
| 0.1 to 0.2.9 | Genesis (and a branch called BlackSheep) |
| 0.2.9.1.1 to 0.2.9.1.7 | Hel, five-part numbers |
| 0.0.0.2 to 0.0.0.37 | Hel, four-part numbers |
| 0.0.38 to 0.0.42, then 0.1.0 to 0.2.70 | Hel, three-part numbers |
| 1.0.0 | Skadi |

## Why it took several checks

In the table further down you will see that I found parts that were too close to Stockfish more than once. A fair
question is: did you not know what you had borrowed? No, not completely. There are three reasons.

**The closeness came in by a way I did not expect.** Early on I made an experimental version, Hel 0.2.9.1.3, with
three options built on ideas from Stockfish 11's evaluation. I believed that Stockfish code from that experiment had
stayed in Hel. Before the release I went back to nine saved versions, from Genesis 0.1 on, and had them checked. No
copied Stockfish code was found in any of them, and the routines that followed Stockfish were not there yet in
0.2.9.1.3 or 0.2.9.1.4. They came in 0.2.9.1.5, when the AI assistant, Claude, wrote a new search and faster board
code for me. It was described as well-known techniques in new code. Most of it was, but Claude has learned from a
large amount of public text, and several parts took Stockfish's form: the same thresholds, the same order of steps,
and in some places the same formula. I did not know this at the time, and I had no list. So I first removed the parts
I knew of, and the rest had to be found by looking for them. The same thing happened once more on a small scale in Hel
0.2.29. Since then, new parts are compared with Stockfish's source, both for text and for form, before they are kept.

**I first looked for the wrong thing.** The early checks looked mostly for copied text. But a routine can take the
same steps as another one without sharing more than a formula. When I began to compare the form as well, I found parts
that had been there since 0.2.9.1.5.

**Some things came back another way.** To keep away from Stockfish I read engines with the free MIT license instead. I
had removed the old singular extensions before Hel 0.1.0. Later I happened to go on in the wrong chat session, where I
had only meant to discuss ideas from Caissa, and suddenly there was a Hel 0.1.16 with five new options. One of them
was singular extensions in a form after Caissa. It did well in the tests, so it stayed. But that form turned out to
belong to the same family as Stockfish's, and I had to replace it once more. When I looked for another way to write
the "improving" flag, I read three MIT engines, and all three used Stockfish's rule. This is no criticism of those
engines. A license tells you what you may do with the code. It does not tell you where an idea was born.

Now I work in one session at a time, every version has its own folder, and the origin of each new idea is written down
when it is tried. The check of the old versions is described in [SIMILARITY.md](SIMILARITY.md).

### What does a match mean?

Chess engines have learned from each other for decades. When I find something in Skadi that is also in Stockfish, it
may come from there. It may also come from an older program or a paper that both build on, or it may be the only
natural way to do it. Singular extensions were in Deep Thought, and the idea behind capture cutoffs, ProbCut, was
published by Michael Buro in 1995. A comparison can show that two programs are alike. It cannot show who was first.

So I do not ask only "is this in Stockfish?". I sort what I find like this:

1. It follows Stockfish's text or steps, and there is another way to do it. Then I rewrite it or remove it.
2. It is an idea with a known source. Then I credit it.
3. It is common knowledge with one natural form. Then I keep it and explain it.

I cannot promise that nothing is left. I can tell you what I have checked and how, and that is what this document is
for. If you find something I have missed, please tell me. I will look at it, and then rewrite it, credit it or explain
it.

## Milestones

| Version | What changed |
|---|---|
| Hel 0.1.0 | I replaced the Stockfish-like parts I knew of (history and SEE pruning, the null-move form, the LMR table, fifty-move scaling and others) with my own designs. |
| Hel 0.2.0 | My own NNUE network becomes the default evaluation, trained on Hel's own self-play. |
| Hel 0.2.x | The networks grow from 128 to 512 neurons with output buckets, a mirrored input layer and extra layers. Exact endgame tables of my own are added for small endings. |
| Hel 0.2.23 | The first systematic check against Stockfish's source. Three basic routines followed other engines too closely: the magic bitboard set-up and the pin detection followed Stockfish, and the static exchange evaluation followed Ethereal. I wrote them again from the general method. These routines have only one right answer, and I checked that the new ones give it. |
| Hel 0.2.31 | The second check, this time of the form of the search and not only the text. Singular extensions (which had come back by way of Caissa) and the aspiration step had Stockfish's form, and I rewrote them in my own. The capture cutoff had the form of Stockfish's ProbCut, and I removed it. |
| Hel 0.2.55 | A clean build with no classical evaluation at all. This is the base for Skadi. |
| Hel 0.2.61 | A third check, after I had read how other engines were criticised. The "improving" flag and its use in reverse futility pruning still had Stockfish's form. I replaced them with a simpler form of my own (see "Shared ideas, explained" below). In 1,000 test games against the old form the result was equal (+0.7 Elo). |
| Hel 0.2.65 | The bookkeeping of the root moves still followed Stockfish's steps (mark all other moves, then a stable sort). I replaced it with my own form, where a move that takes the lead steps to the front at once. The order of the moves is the same as before. |
| Hel 0.2.66 to 0.2.70 | The widest check, where the whole search was compared with eight Stockfish versions from 5 to 19, for form as well as text. Five places shared a form with one or more of them, and I replaced all five. They are listed under "What the widest check changed" below. |
| Skadi 1.0 | First public release. The code of Hel 0.2.70 without everything that belongs to the lab. It plays move for move like Hel 0.2.70. |

Many ideas were tried and discarded along the way. Each new idea started as a separate option, switched off by
default, and became part of the engine only after it passed a match test.

## The network and its data

Skadi's network is trained only on positions from Hel's own self-play, with scores from Hel's own search. The lineage
is as follows, and [NETWORK.md](NETWORK.md) has the details. The earliest classical evaluation weights in the lab were
fitted to positions labelled by Stockfish (a set called PGN40K). The next evaluation, Self Eval, started from hand-set
weights, not from PGN40K, and learned only from the results of Hel's own games. SelfEval2 followed the same way. The
list of terms in these evaluations was modelled on Stockfish 11, and some formulas were close to it. They are not part
of Skadi. The first networks were trained on data generated with SelfEval2, and every later network on data generated
by Hel's previous networks. **Skadi's network contains no data from those early steps.** It is trained on the data of
later generations only, and no weights are carried over from one network to the next. No third-party network or
dataset is included or used.

I trained the networks with **bullet** (Jamie Whiting, MIT). bullet is a training tool and is not part of Skadi. The
layered network shape follows bullet's published examples, and the inference code in Skadi is my own.

## Credits for ideas

After the checks described in this document, I know of no code in Skadi that is copied from another engine. Some of
its ideas come from others, and I credit them here.

| Idea | Origin |
|---|---|
| NNUE (efficiently updatable neural network evaluation) | Yu Nasu |
| Output buckets and hidden layers in the network | bullet examples (Jamie Whiting, MIT); widely used |
| Correction history | Caissa (Michał Witanowski, MIT); non-pawn key after Starzix |
| Continuation correction, root singular test | Caissa 2.0 (Michał Witanowski, MIT) |
| Late move reductions counted in fractions of a ply, with one weight for each reason | Caissa (Michał Witanowski, MIT) and Renegade (Krisztián Peőcz, MIT); my own terms and numbers |
| Singular extensions | Deep Thought (Anantharaman, Campbell, Hsu); my own form ("Elton Singular") |
| Low-depth extension of the hash move | Hobbes ("LDSE", Dan Kelsey, MIT) |
| Continuation history (as extra contexts in my Context History) | widely used; found in all five MIT engines I read |
| Remembering PV nodes in the hash table (TT-PV) | first seen in Stockfish (2019), widely used (Hobbes, Zangdar, Prune); my own form |
| Keeping a proven mate in multi-threaded search | Stockfish's thread voting protects decisive values; my own, simpler rule |
| The "improving" flag (static evaluation compared with two plies earlier) | a general idea, used by Stockfish and many other engines; my own use of it, see below |
| Opposite-coloured bishop endings with two passed pawns | endgame theory (for example Dvoretsky) |
| Random numbers for the hash keys and the magic bitboards | SplitMix64 (Steele, Lea and Flood; Vigna) and xorshift64* (Vigna) |
| Alpha-beta, PVS, null move, late move reductions, quiescence search, transposition table, magic bitboards, Lazy SMP | well-known techniques, implemented in my own form |

Skadi's own ideas include Context History (move ordering from learned cut probabilities), Margin LMP, Meja
King Hunt, Kalman aspiration windows, margins in learned error units, Clock Ratio and spend-plan time management, Fifty Fade, the reuse
of helper threads between moves, and self-generated endgame tables computed at startup (including an exact KBNvK
table).

## How similar is Skadi to Stockfish?

I measured the search code with chess-search-overlap (MIT), a public tool that counts how many statements two engines
share after names and numbers have been removed.

| Comparison | Shared statements |
|---|---|
| Skadi and Stockfish 5 | 6.3 % |
| Skadi and Stockfish 8, 9, 10, 11, 13, 16 and 19 | 7.3 to 9.1 % |
| Nine other open source engines and today's Stockfish | 4.7 to 12.0 % |
| Skadi and the same nine engines | 4.3 to 11.1 % |
| Today's Stockfish and its own versions 15, 16 and 17 | 28 to 48 % |

The nine engines are Alexandria, Berserk, Caissa, Ethereal, Halogen, Obsidian, PlentyChess, Quanticade and Renegade.
Skadi is as close to Stockfish as they are, which is what one can expect from programs that solve the same problem
with the same well-known methods. None of the shared statements is long, and no tables of numbers are shared.

A percentage does not prove anything on its own, so the search, the move picker, the static exchange evaluation, the
time management, the hash table, the network code and the threading were also read side by side with the Stockfish
source. No copied code was found. The limits of the check are these: Stockfish 6, 7, 12, 14, 15, 17 and 18 were not
read, and the nine other engines were measured but not read line by line.

## What the widest check changed

| Part | Before | Now |
|---|---|---|
| Hash scores near the fifty-move limit | Not used from a fixed count, as in Stockfish | Not used if the rest of the search could reach the limit, so the rule depends on the depth |
| Moves tried without success | Two lists, quiet moves and captures, with Stockfish's sizes | One list, in the order the moves were tried |
| Null move, extra reduction | A division with a cap of three plies, as in Stockfish | A smooth curve that levels out at four plies |
| Razoring | A margin below alpha, then a quiescence search | **Elton Lift**: can any capture or promotion lift the position back to alpha? If not, the node is cut |
| Age in the hash table | Eight plies off for each search, as in Stockfish 8 to 19 | **Dion Fade**: the worth of an entry fades on a curve and is halved after two searches |

None of this cost any measurable strength. The first two changes were tested together in 500 games (107 wins, 296
draws, 97 losses), and the next two together in 1,000 games (90 wins, 845 draws, 65 losses, about +9 Elo). Dion Fade
was tested alone in another 1,000 games, and the result was equal (223 wins, 565 draws, 212 losses, about +4 Elo).
Elton Lift also removed an old fault: in some drawn endings with rook against bishop, the old razoring could make the
engine believe that it was winning.

## Shared ideas, explained

If you read the source and know other engines, you will recognise some steps. These are the ones I know of, and why
they are there.

**The order of the moves.** The move picker tries the hash move, good captures, two killer moves, quiet moves and last
the bad captures. Nearly all engines use this basic order, and Stockfish did for many years. The scores that sort the
quiet moves are my own (Context History).

**Static exchange evaluation.** Skadi writes the exchange as a list of gains and resolves it from the end. This is the
textbook method, described on the Chess Programming Wiki. Stockfish 5 also used it. Stockfish 8 and later use another
one.

**Captures in quiescence search.** Skadi skips a capture if the whole exchange cannot bring the score up to alpha. Hel
has done this since its first lab versions (0.0.0.3). Stockfish 19 makes the same test. The margin is my own.

**Pruning by the reduced depth.** When Skadi decides whether to skip a quiet move, it uses the depth that remains
after the late move reduction. This idea comes from Stockfish, which had it in version 5, and it is common today. The
reduction and the margins, which are counted in learned error units, are my own.

**Quiet moves against the king.** Margin LMP skips the late quiet moves, but not those that give check or go to a square
next to the enemy king (Meja King Hunt, since 1.1.0). Sparing moves that give check is common in chess engines. The squares
next to the king, and the way the move picker sorts out the other moves, are my own.

**No hash move, one ply less.** A position without a hash move is searched one ply shallower (internal iterative
reduction). The idea is widely used. Skadi does it from depth 4 and Stockfish 19 from depth 6.

**The update of the capture history.** An entry is pulled back towards zero in proportion to its size. Nearly all
engines use this formula. The bonus that goes into it is my own, and the quiet moves use something else (Context
History).

**Reverse futility pruning down to depth 8, and clearing the killer moves two plies ahead.** Both are common habits in
chess engines. Each is a single number or a single line, and there is no other natural way to write them.

**When the correction history learns.** The table learns only when the search result really says that the static
evaluation was wrong, and in which direction. A condition like this is common in engines with a correction history,
Stockfish included. The idea of the table is credited to Caissa above.

**Threads that skip depths.** In multi-threaded search, each helper thread skips every third depth, so that the
threads do not all do the same work. This is a general Lazy SMP idea. It came into my engine in an early branch called
BlackSheep, and the notes from that time call it a "Stockfish-style research idea". Stockfish 9 and 10 used tables for
it. Skadi has one simple rule of its own.

**The shape of the network.** The layers after the first one have 16 and 32 neurons. These sizes follow the examples
that come with bullet, and Stockfish uses the same. Skadi's sixteen output buckets (by the number of pieces, and by
whether a queen is left on the board), the code and the training data are my own.

**The "improving" flag.** I checked it against Stockfish 11, 13, 16 and 19. Hel's old rule had Stockfish's form, so I
replaced it. The core of the new rule, "is my static evaluation better than two plies ago?", is the general idea
behind "improving", and Stockfish 19 writes that comparison the same way, since there is hardly another way to write
it. Skadi differs in two places. When there is no value two plies back (after a check), it does not count as
improving. In reverse futility pruning the margin is halved when improving, instead of being reduced by one ply (older
Stockfish) or by a separate deduction (Stockfish 19). I tested other forms, with a threshold or with a trend along the
line, but they were weaker. I preferred to explain the simple form openly rather than use a worse one just to look
different.

**Benchmark positions.** The bench command searches fourteen positions: the start position, four perft test positions
from the Chess Programming Wiki ("Kiwipete" and positions 3, 5 and 6), and nine further middlegame and endgame
positions. Three of them, the start position, Kiwipete and position 3, are also in Stockfish's benchmark list
(Stockfish 11, 16 and 19), because they are standard test positions that many engines use. The other eleven are not in
Stockfish's list.

## Names

Hel and Skadi come from Norse mythology. Skadi was born in Hel. Meja, Elton, Belou and Dion are my grandchildren, and
several features carry their names (see [NAMES.md](NAMES.md)). I use only these names for new features, so that no
part of the engine borrows a name from another engine. I also renamed identifiers that matched Stockfish's, so that no
name suggests a shared origin.

## How Skadi was made

I develop Skadi with the help of **Claude** (Anthropic), an AI assistant, in short working sessions. The first
versions, Genesis and the earliest Hel, were made with the help of **ChatGPT** (OpenAI), and some of the board code
from that time is still in Skadi. Claude came in with Hel 0.2.9.1.5. Claude wrote much of the code and the tools,
carried out the reviews (including the checks against Stockfish's source described above) and drafted the
documentation. I set the direction, the requirements and the decisions, and I ran every test match on my own
computers. I say this openly because I think it is the honest way to describe the project.

## About the author

I have followed chess computers since I got my first one in 1985. Since 1987 I have been a member of SSDF, the Swedish
Chess Computer Association, where I took part in testing chess computers the old way, with long games only. As a
curiosity, I once translated a version of HIARCS into Swedish for its author, Mark Uniacke, at the time when the
program was at its most popular.

When I started on my own engine, I found that the existing graphical interfaces lacked several functions I needed for
testing, which made the first weeks frustrating. So I wrote my own GUI for UCI engines, **Blacksheep Chess Studio**,
named as the black sheep among the established interfaces. It is a separate project, and if anything I am even more
pleased with it than with the engine. Both began from the same lifelong interest. I plan to release it shortly after
Skadi 1.0.

Jan Nyström

## License

Skadi is released under the MIT license. See `LICENSE`.
