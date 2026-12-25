# About the names

<p align="center"><img src="images/skadi_skiing.jpg" width="360" alt="Skadi on skis in a winter chess landscape"></p>

Skadi was written in Sweden, and its names come from Norse mythology.

The development engine is called **Hel**, after the ruler of the realm of the dead: a figure of endings, stillness and the
inevitable. Every idea was tried in Hel first, measured, and then kept or thrown away.

The finished engine is called **Skadi** (Old Norse *Skaði*), the goddess of winter and the hunt, who stands for precision and
cold clarity. Skadi was born in Hel.

Many features carry the names of my grandchildren: Meja, Elton, Dion and Belou. Only these four names are used for new features,
so that no part of the engine borrows a name from another engine. In the code you will find, among others:

| Name | What it is |
|---|---|
| Meja | the search itself (`meja_search.cpp`) and the move picker |
| Meja King Hunt | late quiet moves against the enemy king are still searched |
| Elton Context History | the order of the quiet moves, learned as log odds from eight small contexts |
| Elton Lift | leaves a hopeless node when no capture can lift it back to alpha |
| Elton Singular | extends a hash move that is clearly better than all others |
| Elton Fifty Fade | lets the evaluation fade towards a draw as the fifty-move counter runs |
| Elton Kalman Aspiration | sets the search window with a Kalman filter |
| Elton Endgame | own endgame tables and draw rules |
| Elton Spend Plan, Clock Ratio, Spend Feedback | time management |
| Dion Fade | what a hash entry is worth fades with its age |
| Belou Threads | the helper threads keep what they have learned from move to move |
