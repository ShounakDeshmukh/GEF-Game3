#pragma once

// Game-defined components. The engine stores them through add<T>/get<T>/each<T>
// without knowing their types.

// One brick of the wall. hits is how many more hits break it.
struct Brick {
  int hits = 1;
  int points = 0;
};

// The ball. Only one is ever live.
struct Ball {};
