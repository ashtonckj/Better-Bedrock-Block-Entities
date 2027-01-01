#pragma once

namespace bbbe::render {

// The game draws the board and the text of a sign in one go. While a HiddenBoard exists it draws only the text, so that
// the board can be part of the terrain. Main thread only.
class HiddenBoard {
public:
    explicit HiddenBoard(bool hangingSign);
    ~HiddenBoard();

    HiddenBoard(HiddenBoard const&)            = delete;
    HiddenBoard& operator=(HiddenBoard const&) = delete;

private:
    void*** mModel{}; // the model, seen as a pointer to its function table
    void**  mTable{};
};

// False if this does not work in this version of the game. Signs with text have to stay vanilla then.
[[nodiscard]] bool canHideBoards();

} // namespace bbbe::render
