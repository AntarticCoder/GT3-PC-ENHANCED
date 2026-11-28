/* disc_image_none.cpp - no disc image on the PS Vita (disc_image.h).
 *
 * On the PC the launcher can play straight from a disc image (its Play tab >
 * Disc): the game's files are read out of the image's volume in place.  On
 * the Vita the game files are always an installed data folder, the PC
 * launcher's install copied over (docs/vita.md "Installing"): a data folder
 * that names an image is refused with a message saying so. */
#include "platform/disc_image.h"

namespace disc_image {

bool mount(const std::string &, const std::string &, const std::string &, std::string *error)
{
    if (error != nullptr)
        *error = "playing from a disc image is not supported on the PS Vita: install the game with the GT3 launcher "
                 "on a PC and copy its data folder (docs/vita.md)";
    return false;
}

bool mounted() { return false; }

const std::string &image_path()
{
    static const std::string none;
    return none;
}

const File *find(const std::string &) { return nullptr; }

const std::vector<File> &files()
{
    static const std::vector<File> none;
    return none;
}

bool read(const File &, uint64_t, void *, uint32_t) { return false; }

std::shared_ptr<const std::vector<uint8_t>> unpacked(const File &) { return nullptr; }

} // namespace disc_image
