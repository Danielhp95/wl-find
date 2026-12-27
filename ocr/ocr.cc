#include "ocr.hh"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace wlfind {

namespace {

// All of `fd` up to `size` bytes; the count read, short only at its end.
size_t read_all(int fd, uint8_t* into, size_t size) {
    size_t have = 0;
    while (have < size) {
        ssize_t got = read(fd, into + have, size - have);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) throw std::runtime_error(std::string("cannot read the image: ") + std::strerror(errno));
        if (got == 0) break;
        have += static_cast<size_t>(got);
    }
    return have;
}

}  // namespace

Image read_ppm(int fd) {
#ifdef F_SETPIPE_SZ
    // grim writes 27 MB for a 3840x2400 output: fewer, larger reads. It fails
    // on what is no pipe, which is as well.
    fcntl(fd, F_SETPIPE_SZ, 1 << 20);
#endif
    // The header is a few dozen bytes, but its length is not known until it
    // is read: a first piece that surely holds it, and the pixels after it.
    std::vector<uint8_t> head(4096);
    size_t have = read_all(fd, head.data(), head.size());
    size_t at = 0;
    // A number of the header, past any space and "# comments" before it.
    auto number = [&]() -> long {
        for (;;) {
            while (at < have && std::isspace(head[at])) at++;
            if (at < have && head[at] == '#') {
                while (at < have && head[at] != '\n') at++;
                continue;
            }
            break;
        }
        if (at >= have || !std::isdigit(head[at])) throw std::runtime_error("not a PPM: its header is cut short");
        long value = 0;
        while (at < have && std::isdigit(head[at]) && value < 1000000) value = value * 10 + (head[at++] - '0');
        return value;
    };
    if (have < 2 || head[0] != 'P' || head[1] != '6') throw std::runtime_error("not a PPM (P6), as grim -t ppm writes");
    at = 2;
    long width = number();
    long height = number();
    long depth = number();
    // A few screens side by side at the most: not the gigabytes a wrong
    // header may ask for.
    if (width < 1 || height < 1 || width > 32768 || height > 32768 || width * height > (1L << 27))
        throw std::runtime_error("a PPM of no size, or of too great a one");
    if (depth != 255) throw std::runtime_error("a PPM that is not of 8 bits a channel");
    // One space ends the header, whatever byte follows it.
    if (at >= have || !std::isspace(head[at])) throw std::runtime_error("not a PPM: its header is cut short");
    at++;

    Image image;
    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    size_t size = static_cast<size_t>(width) * height * 3;
    image.data.resize(size);
    size_t from_head = std::min(have - at, size);
    std::memcpy(image.data.data(), head.data() + at, from_head);
    if (from_head + read_all(fd, image.data.data() + from_head, size - from_head) < size)
        throw std::runtime_error("the PPM is cut short");
    return image;
}

namespace {

// How one axis is resampled: output pixel i is the sum of `count[i]` input
// pixels from `first[i]` on, by the weights from `offset[i]` on.
struct Taps {
    std::vector<int> first, count, offset;
    std::vector<float> weight;
};

Taps taps(int from, int to) {
    Taps t;
    t.first.resize(to);
    t.count.resize(to);
    t.offset.resize(to);
    double scale = static_cast<double>(from) / to;
    for (int i = 0; i < to; i++) {
        t.offset[i] = static_cast<int>(t.weight.size());
        if (to < from) {
            // Shrinking: the input pixels under [i, i + 1) × scale, each by
            // its share of that span.
            double a = i * scale, b = (i + 1) * scale;
            int first = static_cast<int>(std::floor(a));
            int last = std::min(static_cast<int>(std::ceil(b)), from);
            t.first[i] = first;
            t.count[i] = last - first;
            for (int j = first; j < last; j++)
                t.weight.push_back(static_cast<float>((std::min<double>(j + 1, b) - std::max<double>(j, a)) / scale));
        } else {
            // Enlarging: between the two input pixels about the middle of
            // the output one.
            double centre = (i + 0.5) * scale - 0.5;
            int first = static_cast<int>(std::floor(centre));
            float along = static_cast<float>(centre - first);
            if (first < 0) {
                first = 0;
                along = 0;
            }
            if (first >= from - 1) {
                t.first[i] = from - 1;
                t.count[i] = 1;
                t.weight.push_back(1);
            } else {
                t.first[i] = first;
                t.count[i] = 2;
                t.weight.push_back(1 - along);
                t.weight.push_back(along);
            }
        }
    }
    return t;
}

}  // namespace

void to_planes(const Image& image, Rect from, int width, int height, float* planes) {
    to_planes(image, from, width, height, planes, 0, height);
}

void to_planes(const Image& image, Rect from, int width, int height, float* planes, int first, int last) {
    Taps across = taps(from.x2 - from.x1, width);
    Taps down = taps(from.y2 - from.y1, height);
    // An input row resampled across, three samples a pixel as it is stored.
    // Enlarging takes each row for several output rows: the last few stay.
    const int kept = 4;
    std::vector<float> rows(static_cast<size_t>(kept) * width * 3);
    int row_of[kept];
    std::fill(row_of, row_of + kept, -1);
    int next = 0;
    auto resampled = [&](int y) -> const float* {
        for (int k = 0; k < kept; k++)
            if (row_of[k] == y) return &rows[static_cast<size_t>(k) * width * 3];
        int k = next;
        next = (next + 1) % kept;
        row_of[k] = y;
        float* out = &rows[static_cast<size_t>(k) * width * 3];
        const uint8_t* in = &image.data[(static_cast<size_t>(from.y1 + y) * image.width + from.x1) * 3];
        for (int x = 0; x < width; x++) {
            const uint8_t* pixel = in + static_cast<size_t>(across.first[x]) * 3;
            const float* weight = &across.weight[across.offset[x]];
            float r = 0, g = 0, b = 0;
            for (int j = 0; j < across.count[x]; j++, pixel += 3) {
                r += weight[j] * pixel[0];
                g += weight[j] * pixel[1];
                b += weight[j] * pixel[2];
            }
            out[x * 3] = r;
            out[x * 3 + 1] = g;
            out[x * 3 + 2] = b;
        }
        return out;
    };

    const size_t plane = static_cast<size_t>(width) * height;
    std::vector<float> sum(static_cast<size_t>(width) * 3);
    for (int y = first; y < last; y++) {
        std::fill(sum.begin(), sum.end(), 0.0f);
        for (int j = 0; j < down.count[y]; j++) {
            const float* row = resampled(down.first[y] + j);
            float weight = down.weight[down.offset[y] + j];
            for (int x = 0; x < width * 3; x++) sum[x] += weight * row[x];
        }
        float* blue = planes + static_cast<size_t>(y) * width;
        float* green = blue + plane;
        float* red = green + plane;
        const float to_unit = 2.0f / 255.0f;
        for (int x = 0; x < width; x++) {
            red[x] = sum[x * 3] * to_unit - 1;
            green[x] = sum[x * 3 + 1] * to_unit - 1;
            blue[x] = sum[x * 3 + 2] * to_unit - 1;
        }
    }
}

namespace {

// Pixels that touch, corners included, as one blob: its box, half open, how
// many pixels it has and what they add up to.
struct Blob {
    int x1, y1, x2, y2;
    double sum;
    long pixels;
};

// The blobs of a `width` by `height` picture: `value(x, y)` is above 0 for a
// pixel that is part of one, and is what it adds to its blob's sum.
template <typename Value>
std::vector<Blob> blobs_of(int width, int height, Value value) {
    // By runs: a run of pixels along a row joins the blobs of the runs it
    // touches in the row above.
    struct Growing {
        int parent;
        Blob blob;
    };
    std::vector<Growing> blobs;
    auto root = [&](int i) {
        while (blobs[i].parent != i) {
            blobs[i].parent = blobs[blobs[i].parent].parent;
            i = blobs[i].parent;
        }
        return i;
    };
    struct Run {
        int x1, x2, blob;
    };
    std::vector<Run> above, here;
    for (int y = 0; y < height; y++) {
        here.clear();
        size_t first_above = 0;
        for (int x = 0; x < width;) {
            double v = value(x, y);
            if (!(v > 0)) {
                x++;
                continue;
            }
            int x1 = x;
            double sum = 0;
            for (; x < width && (v = value(x, y)) > 0; x++) sum += v;
            int blob = static_cast<int>(blobs.size());
            blobs.push_back({blob, {x1, y, x, y + 1, sum, x - x1}});
            // Runs above that end before this one starts touch none of the
            // runs still to come either.
            while (first_above < above.size() && above[first_above].x2 < x1) first_above++;
            for (size_t k = first_above; k < above.size() && above[k].x1 <= x; k++) {
                int a = root(above[k].blob), b = root(blob);
                if (a == b) continue;
                Blob& into = blobs[a].blob;
                const Blob& other = blobs[b].blob;
                into.x1 = std::min(into.x1, other.x1);
                into.y1 = std::min(into.y1, other.y1);
                into.x2 = std::max(into.x2, other.x2);
                into.y2 = std::max(into.y2, other.y2);
                into.sum += other.sum;
                into.pixels += other.pixels;
                blobs[b].parent = a;
            }
            here.push_back({x1, x, blob});
        }
        std::swap(above, here);
    }
    std::vector<Blob> whole;
    for (size_t i = 0; i < blobs.size(); i++)
        if (blobs[i].parent == static_cast<int>(i)) whole.push_back(blobs[i].blob);
    return whole;
}

using Shade = std::array<int, 3>;

// How far apart two shades are, in the channel they are furthest apart in.
int apart(const Shade& a, const Shade& b) { return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}); }

Shade shade_at(const Image& image, int x, int y) {
    const uint8_t* pixel = &image.data[(static_cast<size_t>(y) * image.width + x) * 3];
    return {pixel[0], pixel[1], pixel[2]};
}

// Ink no further than this from its ground is no writing, and two grounds no
// further apart are one.
const int FAINTEST = 24;

// What part of an image is written on: the commonest shade of each channel, as
// text covers less of a line than its ground does. Counted a few shades
// together, as a ground is seldom one shade exactly.
Shade ground_of(const Image& image, Rect box) {
    std::array<std::array<long, 256>, 3> count{};
    for (int y = box.y1; y < box.y2; y++)
        for (int x = box.x1; x < box.x2; x++) {
            const Shade shade = shade_at(image, x, y);
            for (int c = 0; c < 3; c++) count[c][shade[c]]++;
        }
    Shade ground = {0, 0, 0};
    for (int c = 0; c < 3; c++) {
        long most = -1;
        for (int v = 0; v < 256; v++) {
            long about = 0;
            for (int d = std::max(v - 2, 0); d <= std::min(v + 2, 255); d++) about += count[c][d];
            // Of shades as common, the one most common itself.
            if (about > most || (about == most && count[c][v] > count[c][ground[c]])) {
                most = about;
                ground[c] = v;
            }
        }
    }
    return ground;
}

// Some columns of a line's box that are on one ground.
struct Stretch {
    int from, to;
    Shade ground;
};

// Most lines are one stretch, but a label, what is selected and the parts of a
// status line are each on a ground of their own: a column is on the one there
// is most of about it.
std::vector<Stretch> stretches_of(const Image& image, Rect box) {
    const int height = box.y2 - box.y1, width = box.x2 - box.x1, reach = std::max(2, height / 4);
    std::vector<Shade> grounds = {ground_of(image, box)};
    for (int x = box.x1; x < box.x2; x += height / 2 + 1) {
        const Shade here = ground_of(image, {x, box.y1, std::min(x + height, box.x2), box.y2});
        if (std::all_of(grounds.begin(), grounds.end(), [&](const Shade& known) { return apart(here, known) > FAINTEST; })) grounds.push_back(here);
    }
    if (grounds.size() == 1) return {{0, width, grounds[0]}};
    // How much there is of each up to a column, on the rows in the middle: the
    // others may show the ground of the line above, or of the one below.
    std::vector<std::vector<int>> up_to(grounds.size(), {0});
    for (int x = box.x1; x < box.x2; x++)
        for (size_t g = 0; g < grounds.size(); g++) {
            int rows = 0;
            for (int y = box.y1 + height / 4; y < box.y2 - height / 4; y++) rows += apart(shade_at(image, x, y), grounds[g]) <= FAINTEST / 2;
            up_to[g].push_back(up_to[g].back() + rows);
        }
    std::vector<Stretch> stretches;
    for (int x = 0; x < width; x++) {
        auto about = [&](size_t g) { return up_to[g][std::min(x + reach + 1, width)] - up_to[g][std::max(x - reach, 0)]; };
        size_t most = 0;
        for (size_t g = 1; g < grounds.size(); g++)
            if (about(g) > about(most)) most = g;
        if (stretches.empty() || stretches.back().ground != grounds[most]) stretches.push_back({x, x, grounds[most]});
        stretches.back().to = x + 1;
    }
    return stretches;
}

// One space between words, and none at either end.
std::vector<Letter> tidy(const std::vector<Letter>& line) {
    std::vector<Letter> letters;
    for (const Letter& letter : line)
        if (letter.text != " " || (!letters.empty() && letters.back().text != " ")) letters.push_back(letter);
    if (!letters.empty() && letters.back().text == " ") letters.pop_back();
    return letters;
}

}  // namespace

Ink ink_of(const Image& image, Rect box) {
    Ink ink;
    ink.width = box.x2 - box.x1;
    ink.height = box.y2 - box.y1;
    const size_t pixels = static_cast<size_t>(ink.width) * ink.height;
    ink.data.resize(pixels);
    ink.bottom = ink.below = ink.height;
    if (pixels == 0) return ink;

    // A pixel is as inked as it is far from its ground.
    const std::vector<Stretch> stretches = stretches_of(image, box);
    auto at = [&](int x, int y) -> uint8_t& { return ink.data[static_cast<size_t>(y) * ink.width + x]; };
    auto off = [&](int x, int y, const Shade& ground) { return apart(shade_at(image, box.x1 + x, box.y1 + y), ground); };
    for (const Stretch& stretch : stretches)
        for (int y = 0; y < ink.height; y++)
            for (int x = stretch.from; x < stretch.to; x++) at(x, y) = static_cast<uint8_t>(off(x, y, stretch.ground));

    // Two stretches seldom meet in a straight line, as a label has round ends:
    // what reaches from the one into the other is no ink, nor are the pixels
    // that fade between them.
    for (size_t i = 1; i < stretches.size(); i++) {
        ink.seams.push_back(stretches[i].from);
        auto clear = [&](int x, int y, int by, const Shade& there) {
            for (int last = 256; x >= 0 && x < ink.width && (off(x, y, there) <= FAINTEST / 2 || at(x, y) < last); x += by) {
                last = at(x, y);
                at(x, y) = 0;
            }
        };
        for (int y = 0; y < ink.height; y++) {
            clear(stretches[i].from - 1, y, -1, stretches[i].ground);
            clear(stretches[i].from, y, 1, stretches[i - 1].ground);
        }
    }

    // Full ink is as far from its ground as more than a stray pixel or two get.
    // (Over and under a label is the page: only the rows in the middle tell.)
    const int edge = stretches.size() > 1 ? ink.height / 4 : 0;
    std::vector<int> full;
    for (const Stretch& stretch : stretches) {
        std::array<long, 256> count{};
        long area = 0, beyond = 0;
        for (const Stretch& same : stretches)
            for (int y = edge; same.ground == stretch.ground && y < ink.height - edge; y++)
                for (int x = same.from; x < same.to; x++, area++) count[at(x, y)]++;
        full.push_back(255);
        while (full.back() > 0 && (beyond += count[full.back()]) < std::max<long>(3, area / 500)) full.back()--;
        ink.legible = ink.legible || full.back() >= FAINTEST;
    }
    for (size_t i = 0; i < stretches.size(); i++)
        for (int y = 0; y < ink.height; y++)
            for (int x = stretches[i].from; x < stretches[i].to; x++) at(x, y) = full[i] < FAINTEST ? 0 : static_cast<uint8_t>(std::min(255, (at(x, y) * 255 + full[i] / 2) / full[i]));
    if (!ink.legible) return ink;

    // Rules: no stroke of a letter runs along a row for longer than the box
    // is tall, but for the "-->" that a font for code draws as one long arrow
    // through the middle. They are left faint, not blank: no part of a
    // letter's shape, but not ground on which a mark could only have been made
    // up either, as a row of underscores is a rule too.
    const uint8_t faint = 64;
    for (int y = 0; y < ink.height; y++) {
        uint8_t* row = &ink.data[static_cast<size_t>(y) * ink.width];
        const int longest = std::abs(2 * y - ink.height) * 10 < ink.height * 3 ? 3 * ink.height : ink.height;
        for (int x = 0; x < ink.width;) {
            if (row[x] < 128) {
                x++;
                continue;
            }
            int x1 = x;
            while (x < ink.width && row[x] >= 128) x++;
            if (x - x1 <= longest) continue;
            std::fill(row + x1, row + x, faint);
            if (ink.rules.empty() || ink.rules.back().y2 < y) ink.rules.push_back({x1, y, x, y + 1});
            Rect& rule = ink.rules.back();
            rule = {std::min(rule.x1, x1), rule.y1, std::max(rule.x2, x), y + 1};
        }
    }
    // An underline is broken where a letter hangs down through it, and a bit
    // of it between two such is short: what is on a rule's rows, with nothing
    // over it or under it, is more of it.
    auto inked = [&](int x, int y) { return y >= 0 && y < ink.height && at(x, y) >= 128; };
    for (Rect& rule : ink.rules)
        for (int x = 0; x < ink.width; x++)
            for (int y = rule.y1; y < rule.y2 && !inked(x, rule.y1 - 1) && !inked(x, rule.y2); y++) {
                if (!inked(x, y)) continue;
                at(x, y) = faint;
                rule.x1 = std::min(rule.x1, x);
                rule.x2 = std::max(rule.x2, x + 1);
            }

    // The line is the band of rows with the most ink, and with it the bands
    // above and below that are clear of the box's edges, as the dot of an i
    // is. What reaches in from an edge is another line's.
    struct Band {
        int from, to;
        long weight;
    };
    std::vector<Band> bands;
    for (int y = 0; y < ink.height; y++) {
        const uint8_t* row = &ink.data[static_cast<size_t>(y) * ink.width];
        long weight = 0;
        for (int x = 0; x < ink.width; x++)
            if (row[x] >= 128) weight += row[x];
        if (weight == 0) continue;
        if (!bands.empty() && bands.back().to == y) {
            bands.back().to = y + 1;
            bands.back().weight += weight;
        } else {
            bands.push_back({y, y + 1, weight});
        }
    }
    if (bands.empty()) return ink;
    size_t main = 0;
    for (size_t i = 1; i < bands.size(); i++)
        if (bands[i].weight > bands[main].weight) main = i;
    size_t first = main, last = main;
    while (first > 0 && bands[first - 1].from > 0) first--;
    while (last + 1 < bands.size() && bands[last + 1].to < ink.height) last++;
    ink.top = bands[first].from;
    ink.bottom = bands[last].to;
    if (first > 0) ink.above = bands[first - 1].to;
    if (last + 1 < bands.size()) ink.below = bands[last + 1].from;
    for (int y = 0; y < ink.height; y++) {
        if (y >= ink.top && y < ink.bottom) continue;
        uint8_t* row = &ink.data[static_cast<size_t>(y) * ink.width];
        for (int x = 0; x < ink.width; x++)
            if (row[x] >= 128) row[x] = 0;
    }
    return ink;
}

std::vector<Span> ink_columns(const Ink& ink) {
    std::vector<char> inked(static_cast<size_t>(ink.width), 0);
    for (int y = 0; y < ink.height; y++) {
        const uint8_t* row = &ink.data[static_cast<size_t>(y) * ink.width];
        for (int x = 0; x < ink.width; x++) inked[x] |= row[x] >= 128;
    }
    std::vector<Span> spans;
    for (int x = 0; x < ink.width;) {
        if (!inked[x]) {
            x++;
            continue;
        }
        int x1 = x;
        while (x < ink.width && inked[x]) x++;
        spans.push_back({x1, x});
    }
    return spans;
}

std::vector<Letter> join_pieces(const std::vector<std::vector<Letter>>& pieces, const std::vector<int>& cuts, int reach) {
    // How far apart letters are, on the whole: what "the same place" and "a
    // word apart" are measured by.
    std::vector<float> steps;
    for (const auto& piece : pieces)
        for (size_t i = 1; i < piece.size(); i++)
            if (piece[i].text != " " && piece[i - 1].text != " ") steps.push_back(piece[i].middle - piece[i - 1].middle);
    std::sort(steps.begin(), steps.end());
    float pitch = steps.empty() ? static_cast<float>(std::max(reach, 1)) : steps[steps.size() / 2];
    const float same_place = 0.75f * pitch, apart = 1.6f * pitch;

    std::vector<Letter> line;
    if (!pieces.empty()) line = pieces[0];
    for (size_t p = 1; p < pieces.size(); p++) {
        const std::vector<Letter>& next = pieces[p];
        float cut = p - 1 < cuts.size() ? static_cast<float>(cuts[p - 1]) : 0;

        // The longest run of letters that the line so far ends with and the
        // next piece starts with, about the cut: run[i][j] is how many end
        // at letter i of the one and j of the other.
        size_t first = line.size();
        while (first > 0 && line[first - 1].middle >= cut - static_cast<float>(reach) - pitch) first--;
        size_t last = 0;
        while (last < next.size() && next[last].middle <= cut + static_cast<float>(reach) + pitch) last++;
        std::vector<std::vector<int>> run(line.size() - first + 1, std::vector<int>(last + 1, 0));
        int longest = 0;
        size_t at_i = 0, at_j = 0;
        float nearest = 0;
        for (size_t i = first; i < line.size(); i++)
            for (size_t j = 0; j < last; j++) {
                const Letter& a = line[i];
                const Letter& b = next[j];
                if (a.text != b.text) continue;
                int length = run[i - first][j] + 1;
                if (a.text == " ") {
                    // A space is somewhere in its gap, not at a place of
                    // its own, and like any other space: two are the same
                    // one only after letters that are.
                    if (length > 1) run[i - first + 1][j + 1] = length;
                    continue;
                }
                if (std::fabs(a.middle - b.middle) > same_place) continue;
                run[i - first + 1][j + 1] = length;
                float off = std::fabs((a.middle + b.middle) / 2 - cut);
                if (length > longest || (length == longest && off < nearest)) {
                    longest = length;
                    at_i = i;
                    at_j = j;
                    nearest = off;
                }
            }

        std::vector<Letter> sewn;
        if (longest > 0) {
            // Half the run from each: the line up to the middle of it, the
            // next piece from there on.
            size_t back = static_cast<size_t>(longest / 2);
            sewn.assign(line.begin(), line.begin() + static_cast<long>(at_i - back + 1));
            sewn.insert(sewn.end(), next.begin() + static_cast<long>(at_j - back + 1), next.end());
        } else {
            // They agree on nothing. Every letter either of them read is
            // kept, once: one that both read, at about one place, as the
            // piece on whose side of the cut it is has it.
            std::vector<char> not_line(line.size(), 0), not_next(next.size(), 0);
            for (size_t i = 0; i < line.size(); i++) not_line[i] = line[i].text == " " && line[i].middle >= cut;
            for (size_t j = 0; j < next.size(); j++) {
                if (next[j].text == " ") {
                    not_next[j] = next[j].middle < cut;
                    continue;
                }
                for (size_t i = 0; i < line.size(); i++) {
                    if (line[i].text == " " || not_line[i] || std::fabs(line[i].middle - next[j].middle) > pitch / 2) continue;
                    if ((line[i].middle + next[j].middle) / 2 < cut) not_next[j] = 1;
                    else not_line[i] = 1;
                    break;
                }
            }
            size_t i = 0, j = 0;
            int last = -1;
            for (;;) {
                while (i < line.size() && not_line[i]) i++;
                while (j < next.size() && not_next[j]) j++;
                if (i >= line.size() && j >= next.size()) break;
                bool from_line = j >= next.size() || (i < line.size() && line[i].middle <= next[j].middle);
                const Letter& letter = from_line ? line[i++] : next[j++];
                // Where one piece's letters end and the other's begin, they
                // are words apart if they are far apart.
                if (last >= 0 && last != from_line && letter.text != " " && sewn.back().text != " " && letter.middle - sewn.back().middle > apart)
                    sewn.push_back({" ", 1, cut});
                sewn.push_back(letter);
                last = from_line;
            }
        }
        line = std::move(sewn);
    }

    return tidy(line);
}

std::vector<Word> words_of(const std::vector<Letter>& letters, const Ink& ink) {
    std::vector<Span> columns;
    if (ink.legible) columns = ink_columns(ink);
    float top = ink.legible ? static_cast<float>(ink.top) : 0;
    float bottom = ink.legible ? static_cast<float>(ink.bottom) : static_cast<float>(ink.height);

    // How far apart the letters of a word are, on the whole.
    std::vector<float> steps;
    for (size_t i = 1; i < letters.size(); i++)
        if (letters[i].text != " " && letters[i - 1].text != " ") steps.push_back(letters[i].middle - letters[i - 1].middle);
    std::sort(steps.begin(), steps.end());
    float pitch = steps.empty() ? 0.6f * (bottom - top) : steps[steps.size() / 2];
    // The recogniser may have a letter half a letter from where it is; and
    // ink further from a letter's middle than this is not that letter's.
    const float out = pitch / 2, widest = 1.25f * pitch;

    struct Range {
        size_t first, last;
        float x1, x2;
    };
    std::vector<Range> ranges;
    for (size_t i = 0; i < letters.size();) {
        if (letters[i].text == " ") {
            i++;
            continue;
        }
        size_t j = i;
        while (j < letters.size() && letters[j].text != " ") j++;
        // With no ink to go by, half a letter beyond its first and last,
        // and no further than the line goes.
        const float end = static_cast<float>(ink.width);
        ranges.push_back({i, j - 1, std::clamp(letters[i].middle - out, 0.0f, end), std::clamp(letters[j - 1].middle + out, 0.0f, end)});
        i = j;
    }

    for (size_t k = 0; k < ranges.size(); k++) {
        float first = letters[ranges[k].first].middle, last = letters[ranges[k].last].middle;
        if (k == 0) {
            // The line starts where the ink about its first letter does.
            for (const Span& c : columns)
                if (c.x2 > first - out && c.x1 < first + out && first - c.x1 <= widest) {
                    ranges[k].x1 = static_cast<float>(c.x1);
                    break;
                }
        }
        if (k + 1 == ranges.size()) {
            for (auto c = columns.rbegin(); c != columns.rend(); ++c)
                if (c->x2 > last - out && c->x1 < last + out && c->x2 - last <= widest) {
                    ranges[k].x2 = static_cast<float>(c->x2);
                    break;
                }
            continue;
        }
        // Two words part at the gap in the ink between the last letter of
        // one and the first of the next: of the gaps there, the one with
        // the most of itself between the two.
        float next = letters[ranges[k + 1].first].middle;
        float most = 0, from = 0, to = 0;
        // ...the empty ends of the line being gaps as well.
        for (size_t c = 0; c <= columns.size() && !columns.empty(); c++) {
            float gap_from = c == 0 ? 0 : static_cast<float>(columns[c - 1].x2);
            float gap_to = c == columns.size() ? static_cast<float>(ink.width) : static_cast<float>(columns[c].x1);
            float between = std::min(gap_to, next + out) - std::max(gap_from, last - out);
            if (between > most) {
                most = between;
                from = gap_from;
                to = gap_to;
            }
        }
        if (most > 0) {
            ranges[k].x2 = from;
            ranges[k + 1].x1 = to;
        }
    }

    std::vector<Word> words;
    for (Range& r : ranges) {
        // A word between two gaps that are one gap, or the wrong way round,
        // has no ink the gaps part from its neighbours': it is where it
        // was read.
        if (r.x2 <= r.x1) {
            const float end = static_cast<float>(ink.width);
            r.x1 = std::clamp(letters[r.first].middle - out, 0.0f, end);
            r.x2 = std::clamp(letters[r.last].middle + out, 0.0f, end);
        }
        std::string text;
        for (size_t i = r.first; i <= r.last; i++) text += letters[i].text;
        words.push_back({text, r.x1, top, r.x2 - r.x1, bottom - top});
    }
    return words;
}

namespace {

bool is_digit(const std::string& text) { return text.size() == 1 && text[0] >= '0' && text[0] <= '9'; }

// A letter of any alphabet: what is not ASCII is one unless it is among the
// signs before the accented letters (´, ®, ·) or the punctuation, arrows and
// shapes from U+2000 on.
bool is_letter(const std::string& text) {
    if (text.empty()) return false;
    unsigned char c = static_cast<unsigned char>(text[0]);
    if (text.size() == 1) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    unsigned code = c >= 0xf0 ? 0x10000 : c >= 0xe0 ? ((c & 0x0f) << 12) | ((static_cast<unsigned char>(text[1]) & 0x3f) << 6)
        : ((c & 0x1f) << 6) | (static_cast<unsigned char>(text[1]) & 0x3f);
    return code >= 0xc0 && code < 0x2000 && code != 0xd7 && code != 0xf7;
}

bool among(const std::string& text, const char* set) { return text.size() == 1 && std::strchr(set, text[0]) != nullptr; }

float median(std::vector<float> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

// The box of a letter's ink, half open. Not `known` for a letter with no ink of
// its own: one that touches the next, or was read where there is nothing.
struct Shape {
    bool known = false;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

// Ink that hangs together, left to right: a blob, and any over or under it, as
// the dot of an i is over its stem.
std::vector<Shape> clusters_of(const Ink& ink) {
    std::vector<Blob> blobs = blobs_of(ink.width, ink.height, [&](int x, int y) { return ink.data[static_cast<size_t>(y) * ink.width + x] >= 128 ? 1 : 0; });
    std::sort(blobs.begin(), blobs.end(), [](const Blob& a, const Blob& b) { return a.x1 < b.x1; });
    std::vector<Shape> clusters;
    for (const Blob& blob : blobs) {
        Shape next = {true, blob.x1, blob.y1, blob.x2, blob.y2};
        for (size_t k = clusters.size(); k-- > 0;) {
            const Shape c = clusters[k];
            if ((std::min(c.x2, next.x2) - std::max(c.x1, next.x1)) * 2 < std::min(c.x2 - c.x1, next.x2 - next.x1)) continue;
            next = {true, std::min(c.x1, next.x1), std::min(c.y1, next.y1), std::max(c.x2, next.x2), std::max(c.y2, next.y2)};
            clusters.erase(clusters.begin() + static_cast<long>(k));
        }
        clusters.push_back(next);
    }
    std::sort(clusters.begin(), clusters.end(), [](const Shape& a, const Shape& b) { return a.x1 + a.x2 < b.x1 + b.x2; });
    return clusters;
}

// The shape of each letter, and the ink that is no letter's. A letter is read a
// few pixels off its ink, as far as the next one is in small type; but letters
// and ink come in one order, and of all the ways to pair them off in it, this
// is the one that moves the letters least.
std::vector<Shape> pair_off(const std::vector<Letter>& letters, const Ink& ink, std::vector<Shape>& unread) {
    const std::vector<Shape> clusters = clusters_of(ink);
    std::vector<size_t> read;
    std::vector<float> steps = {0.6f * static_cast<float>(ink.bottom - ink.top)};
    for (size_t i = 0; i < letters.size(); i++) {
        if (letters[i].text == " ") continue;
        if (!read.empty() && read.back() + 1 == i) steps.push_back(letters[i].middle - letters[i - 1].middle);
        read.push_back(i);
    }
    const float pitch = std::max(1.0f, median(steps));
    auto text = [&](size_t k) -> const std::string& { return letters[read[k]].text; };
    auto width_of = [&](size_t k) { return pitch * (among(text(k), ".,:;'`|!iIjlft1()[]{}/\\\"") ? 0.45f : among(text(k), "mwMW%@") ? 1.4f : 0.95f); };

    // The least it costs to be done with so many of both, and how many of each
    // the last step to there took.
    struct Step {
        float cost = 1e9f;
        size_t letters = 0, clusters = 0;
    };
    const size_t n = read.size(), m = clusters.size();
    std::vector<Step> best((n + 1) * (m + 1));
    best[0].cost = 0;
    for (size_t i = 0; i <= n; i++)
        for (size_t j = 0; j <= m; j++) {
            // Ink from x1 to x2 is `count` letters side by side: as far as that
            // moves them, and as much wider or narrower than them as it is.
            auto step = [&](size_t count, size_t of_clusters, float cost, int x1 = 0, int x2 = 0) {
                float wide = 0;
                for (size_t k = i; k < i + count; k++) wide += width_of(k);
                float x = static_cast<float>(x1);
                const float width = static_cast<float>(x2 - x1);
                for (size_t k = i; k < i + count && of_clusters > 0; k++) {
                    const float each = width_of(k) / wide * width, off = (letters[read[k]].middle - x - each / 2) / pitch;
                    cost += off * off;
                    x += each;
                }
                if (count > 0 && of_clusters > 0) cost += (count == 1 ? 0.4f : 1.5f) * std::fabs(width - wide) / std::max(width, wide);
                cost += best[i * (m + 1) + j].cost;
                Step& to = best[(i + count) * (m + 1) + j + of_clusters];
                if (cost < to.cost) to = {cost, count, of_clusters};
            };
            // Ink that was not read, which is seldom a whole letter's, and a
            // letter where there is none, which it is seldom sure of.
            const bool tall = j < m && 2 * (clusters[j].y2 - clusters[j].y1) > ink.bottom - ink.top;
            if (j < m) step(0, 1, tall ? 1 : 0.8f);
            if (i < n) step(1, 0, 0.8f * letters[read[i]].confidence);
            if (i == n || j == m) continue;
            const Shape& ink_here = clusters[j];
            step(1, 1, 0, ink_here.x1, ink_here.x2);
            // One letter in two parts, where a thin bit of it is too faint.
            if (j + 1 < m && clusters[j + 1].x1 - ink_here.x2 <= 1) step(1, 2, 0.5f, ink_here.x1, std::max(ink_here.x2, clusters[j + 1].x2));
            // A few that touch, as underscores always do.
            for (size_t count = 2; i + count <= n && static_cast<float>(count) * 0.4f * pitch < static_cast<float>(ink_here.x2 - ink_here.x1); count++)
                step(count, 1, 0.2f * static_cast<float>(count - 1), ink_here.x1, ink_here.x2);
        }
    std::vector<Shape> shapes(letters.size());
    for (size_t i = n, j = m; i > 0 || j > 0;) {
        const Step& step = best[i * (m + 1) + j];
        i -= step.letters;
        j -= step.clusters;
        if (step.letters == 0) unread.insert(unread.begin(), clusters[j]);
        if (step.letters == 0 || step.clusters == 0) continue;
        const Shape &first = clusters[j], &last = clusters[j + step.clusters - 1];
        Shape shape = {step.letters == 1, first.x1, std::min(first.y1, last.y1), std::max(first.x2, last.x2), std::max(first.y2, last.y2)};
        for (size_t k = i; k < i + step.letters; k++) shapes[read[k]] = shape;
    }
    return shapes;
}

// A letter, and its ink.
struct Sign {
    Letter letter;
    Shape shape;
};

// How tall letters are, in pixels: the capitals and the small ones, from the
// row they all stand on.
struct Heights {
    bool known = false;
    float bottom = 0, tall = 0, small = 0;
};

// A line being proofread, a method to a rule.
class Proof {
public:
    Proof(const std::vector<Letter>& letters, const Ink& ink, Fonts& fonts) : ink(ink), fonts(fonts) {
        const std::vector<Shape> shapes = pair_off(letters, ink, unread);
        for (size_t i = 0; i < letters.size(); i++) signs.push_back({letters[i], shapes[i]});
        heights = heights_of(0, signs.size());
        find_cells();
    }

    // Whether another line may yet tell a zero of this one from an O.
    bool in_doubt = false;

    std::vector<Letter> read() {
        if (heights.known) {
            put_marks_right();
            spell_out_signs();
        }
        // (In smaller type, a pixel is too much of a letter.)
        const bool large = heights.tall >= 9;
        if (large || monospaced) tell_l_by_its_tail();
        for (size_t first = 0, last; large && first < signs.size(); first = last) {
            last = first + 1;
            while (last < signs.size() && !stands_apart(last)) last++;
            set_sizes(first, last);
            if (!monospaced) tell_l_from_I(first, last);
        }
        if (monospaced) {
            tell_zeros();
        } else {
            find_underscores_in_an_underline();
        }
        set_spaces();

        std::vector<Letter> letters;
        for (const Sign& sign : signs) letters.push_back(sign.letter);
        return tidy(letters);
    }

private:
    const Ink& ink;
    Fonts& fonts;
    std::vector<Sign> signs;
    std::vector<Shape> unread;
    Heights heights;
    // Where the line is monospaced, how wide a cell of it is.
    bool monospaced = false;
    float cell = 0;

    // The letter in place i, and none before the first or past the last.
    const std::string& text(size_t i) const {
        static const std::string none;
        return i < signs.size() ? signs[i].letter.text : none;
    }
    bool plain(size_t i) const { return is_letter(text(i)) || is_digit(text(i)); }
    void set(size_t i, const std::string& to) { signs[i].letter.text = to; }
    const Shape& shape(size_t i) const { return signs[i].shape; }
    float middle(size_t i) const { return shape(i).known ? static_cast<float>(shape(i).x1 + shape(i).x2) / 2 : signs[i].letter.middle; }
    int at(int x, int y) const { return x >= 0 && x < ink.width && y >= 0 && y < ink.height ? ink.data[static_cast<size_t>(y) * ink.width + x] : 0; }

    // By the letters that are surely as tall as a capital, and those that are
    // surely small. With only one kind to go by, a small letter is about three
    // quarters of a capital.
    Heights heights_of(size_t first, size_t last) const {
        std::vector<float> talls, smalls, bottoms;
        for (size_t i = first; i < last; i++) {
            if (!shape(i).known) continue;
            if (among(text(i), "ABDEFGHIJKLMNPQRTYbdfhkl123456789")) talls.push_back(static_cast<float>(shape(i).y1));
            if (among(text(i), "aegmnpqry")) smalls.push_back(static_cast<float>(shape(i).y1));
            if (plain(i) && !among(text(i), "gjpqyQJ")) bottoms.push_back(static_cast<float>(shape(i).y2));
        }
        if (bottoms.empty() || (talls.empty() && smalls.empty())) return {};
        const float bottom = median(bottoms), small_of_tall = 0.74f;
        const float tall = talls.empty() ? (bottom - median(smalls)) / small_of_tall : bottom - median(talls);
        const float small = smalls.empty() ? tall * small_of_tall : bottom - median(smalls);
        return {tall - small >= 2, bottom, tall, small};
    }

    // The line is monospaced if its letters are whole numbers of cells apart,
    // whatever is between them.
    void find_cells() {
        std::vector<float> steps, to_next;
        for (size_t i = 0, last = signs.size(); i < signs.size(); i++) {
            if (!shape(i).known || !plain(i)) continue;
            if (last < i) steps.push_back(middle(i) - middle(last));
            if (last + 1 == i) to_next.push_back(steps.back());
            last = i;
        }
        if (to_next.size() < 5) return;
        cell = median(to_next);
        if (cell < 2) return;
        float even = 0, cells = 0, length = 0;
        for (float step : steps) {
            const float n = std::round(step / cell);
            if (std::fabs(step - n * cell) >= 0.15f * cell) continue;
            even++;
            cells += n;
            length += step;
        }
        monospaced = even >= 0.8f * static_cast<float>(steps.size());
        if (cells > 0) cell = length / cells;
    }

    // The mark that ink is, by its size and its place on the line, or none.
    std::string mark_of(const Shape& s) const {
        const float tall = heights.tall, w = static_cast<float>(s.x2 - s.x1) / tall, h = static_cast<float>(s.y2 - s.y1) / tall;
        const float top = (heights.bottom - static_cast<float>(s.y1)) / tall, bottom = (heights.bottom - static_cast<float>(s.y2)) / tall;
        if (w <= 0.32f && h <= 0.32f && std::fabs(bottom) <= 0.13f) return ".";
        if (w >= 0.4f && h <= 0.2f && top <= 0.05f) return "_";
        if (w <= 0.32f && h >= 0.8f && top <= 0.85f && bottom <= -0.1f) return "¡";
        if (!monospaced) return "";
        // An apostrophe is narrower for its height, and an I and an l do not go
        // through the line.
        if (w >= 0.7f * h && w <= 0.4f && h <= 0.45f && top >= 0.85f && top <= 1.35f) return "`";
        if (w <= 0.22f && top >= 1 && bottom <= -0.1f) return "|";
        return "";
    }

    // Marks that were read as another, that were not read, and that were made
    // up.
    void put_marks_right() {
        std::erase_if(signs, [&](const Sign& s) {
            return !s.shape.known && ((s.letter.text == "." && s.letter.confidence < 0.9f)
                || (s.letter.text == "_" && s.shape.x2 == 0 && ink.rules.empty() && s.letter.confidence < 0.7f));
        });
        for (size_t i = 0; i < signs.size(); i++) {
            static const std::vector<std::string> doubtful = {"·", "⋅", "。", "´", "'", "‘", "^", ",", "-", "—", "I", "l"};
            if (!shape(i).known || std::find(doubtful.begin(), doubtful.end(), text(i)) == doubtful.end()) continue;
            const std::string mark = mark_of(shape(i));
            if (!mark.empty() && !(text(i) == "," && mark == ".") && !(is_letter(text(i)) && mark != "|")) set(i, mark);
        }
        for (const Shape& found : unread) {
            std::string mark = mark_of(found);
            // (A dot has nothing over it, and a bit of a thin slash the rest of it.)
            bool goes_on = false;
            for (int x = found.x1 - 1; x <= found.x2; x++) goes_on = goes_on || at(x, found.y1 - 2) >= 90;
            if (mark == "." && goes_on) continue;
            const float where = static_cast<float>(found.x1 + found.x2) / 2;
            size_t next = 0;
            while (next < signs.size() && (text(next) == " " || middle(next) < where)) next++;
            size_t last = next;
            while (last > 0 && text(last - 1) == " ") last--;
            // Beside the nearer of the letters either side of it, if it is not
            // a bit of one: in a cell of its own.
            const float far = 1e9f, room = monospaced ? 0.6f * cell : 0, near = monospaced ? 1.2f * cell : 0.8f * heights.tall;
            const bool after = last > 0 && shape(last - 1).known, before = next < signs.size() && shape(next).known;
            // Two of a kind side by side may have been read as one. (The strokes of
            // a double quote are one of it, and so are the halves of a W.)
            auto alike = [&](const Shape& s) { return std::abs(s.x2 - s.x1 - found.x2 + found.x1) <= 1 && std::abs(s.y1 - found.y1) <= 1 && std::abs(s.y2 - found.y2) <= 1; };
            if (mark.empty() && after && alike(shape(last - 1))) mark = text(last - 1);
            if (mark.empty() && before && alike(shape(next))) mark = text(next);
            if (mark.empty() || among(mark, "\"Ww")) continue;
            // It is that of one which was read, but put elsewhere.
            if ((!after && text(last - 1) == mark) || (!before && text(next) == mark)) continue;
            if ((after && where - middle(last - 1) < room) || (before && middle(next) - where < room)) continue;
            const float to_last = after ? static_cast<float>(found.x1 - shape(last - 1).x2) : far, to_next = before ? static_cast<float>(shape(next).x1 - found.x2) : far;
            if (std::min(to_last, to_next) > near) continue;
            signs.insert(signs.begin() + static_cast<long>(to_last <= to_next ? last : next), {{mark, 1, where}, found});
        }
    }

    // Signs that are drawn as one. Fonts for code do so with "->", "!=" and
    // "===", and underscores side by side are one stroke in any: they are as
    // many characters as their ink is long.
    void spell_out_signs() {
        auto typed = [&](size_t i) -> std::string {
            static const std::pair<const char*, const char*> drawn[] = {{"→", "->"}, {"⇒", "=>"}, {"←", "<-"}, {"≠", "!="}, {"≤", "<="}, {"≥", ">="}, {"≡", "==="}, {"▶", "|>"}, {"»", ">>"}, {"«", "<<"}, {"—", "-"}, {"–", "-"}, {"∼", "~"}};
            if (text(i) == "_" || (monospaced && among(text(i), "-=+*#~"))) return text(i);
            for (const auto& [sign, characters] : drawn)
                if (monospaced && text(i) == sign) return characters;
            return "";
        };
        for (size_t last = signs.size(); last > 0; last--) {
            size_t first = last;
            std::string by;
            int x1 = ink.width, x2 = 0;
            bool shared = false;
            for (; first > 0 && !typed(first - 1).empty() && (first == last || (text(first - 1) == "_") == (by[0] == '_')); first--) {
                const Shape& s = shape(first - 1);
                by = typed(first - 1) + by;
                shared = shared || !s.known;
                // (Not the ink of a letter that an underscore touches.)
                if (s.x2 == 0 || (by[0] == '_' && static_cast<float>(s.y1) < heights.bottom - 0.1f * heights.tall)) continue;
                x1 = std::min(x1, s.x1);
                x2 = std::max(x2, s.x2);
            }
            if (x1 >= x2) continue;
            const float wide = static_cast<float>(x2 - x1);
            const size_t count = std::max<size_t>(1, static_cast<size_t>(std::lround(wide / (monospaced ? cell : 0.71f * heights.tall))));
            // (A font may have arrows of its own, which are in one cell.)
            if (count == 1 && last - first == 1 && (by.size() == 1 || text(first) == "→" || text(first) == "←")) continue;
            for (size_t k = by.size(); k-- > 1 && shared;)
                if (by.size() > count && by[k] == by[k - 1]) by.erase(k, 1);
            // "-->" is a longer "->", and "<--" and "!==" of "<-" and "!=".
            while (by.size() < count) by.insert(by.back() == '>' ? 0 : by.size(), 1, by.back() == '>' ? by.front() : by.back());
            const float each = wide / static_cast<float>(by.size());
            const Shape old = shape(first);
            signs.erase(signs.begin() + static_cast<long>(first), signs.begin() + static_cast<long>(last));
            for (size_t k = by.size(); k-- > 0;) {
                const float from = static_cast<float>(x1) + each * static_cast<float>(k);
                signs.insert(signs.begin() + static_cast<long>(first), {{std::string(1, by[k]), 1, from + each / 2}, {true, static_cast<int>(from), old.y1, static_cast<int>(from + each), old.y2}});
            }
            last = first + 1;
        }
    }

    // Whether the word at i is apart from the one before it, on a ground of its
    // own: a label may be in smaller letters than the title it follows.
    bool stands_apart(size_t i) const {
        if (monospaced || i < 2 || text(i - 1) != " " || !shape(i).known || !shape(i - 2).known) return false;
        return std::any_of(ink.seams.begin(), ink.seams.end(), [&](int x) { return x > shape(i - 2).x2 - 2 && x < shape(i).x1 + 2; });
    }

    // One shape at two sizes: as tall as a capital, or as a small letter.
    void set_sizes(size_t first, size_t last) {
        const std::string smalls = "cosuvwxz", talls = "COSUVWXZ";
        const Heights by = heights_of(first, last);
        for (size_t i = first; i < last && by.known; i++) {
            if (!shape(i).known || text(i).size() != 1) continue;
            const float h = by.bottom - static_cast<float>(shape(i).y1), between = (by.tall + by.small) / 2, clear = 0.15f * (by.tall - by.small);
            const size_t as_small = smalls.find(text(i)[0]), as_tall = talls.find(text(i)[0]);
            // (In a proportional font it is seldom a capital without a thought
            // of that.)
            const Letter& letter = signs[i].letter;
            if (as_small != std::string::npos && h > between + clear && (monospaced || (letter.other_confidence >= 0.0001f && letter.other == std::string(1, talls[as_small])))) set(i, std::string(1, talls[as_small]));
            if (as_tall != std::string::npos && h < between - clear) set(i, std::string(1, smalls[as_tall]));
            // ...unless it is among digits: some fonts' figures are no taller
            // than their small letters.
            if (text(i) == "0" && h < between - clear && !is_digit(text(i - 1)) && !is_digit(text(i + 1))) set(i, "o");
        }
    }

    // How tall a letter stands on its line, to a fraction of a pixel: the edge
    // of a stroke lies as far into the pixel as that is inked.
    float stands(size_t i) const {
        const Shape& s = shape(i);
        int edge = 0, over = 0;
        for (int x = s.x1; x < s.x2; x++) {
            edge = std::max(edge, at(x, s.y1));
            over = std::max(over, at(x, s.y1 - 1));
        }
        return heights.bottom - static_cast<float>(s.y1) - 1 + static_cast<float>(edge + over) / 255;
    }

    // Whether a letter has a foot on that side of its stem.
    bool has_foot(size_t i, int side) const {
        const Shape& s = shape(i);
        for (int x = side < 0 ? s.x1 : s.x2 - 1; s.known && x >= s.x1 && x < s.x2 && at(x, (s.y1 + s.y2) / 2) < 100; x -= side)
            if (at(x, s.y2 - 1) >= 100) return true;
        return false;
    }

    // In most fonts an l has a foot to the right and none to the left, as
    // neither a 1 nor an I has. Where it stands on a slab, it is often read as
    // a 1, if seldom without a thought of the l.
    void tell_l_by_its_tail() {
        const std::string twin = monospaced ? "1" : "I";
        auto tailed = [&](size_t i) { return has_foot(i, 1) && !has_foot(i, -1); };
        bool tails = false;
        for (size_t i = 0; i < signs.size(); i++) {
            if ((text(i) != "l" && text(i) != twin) || !tailed(i)) continue;
            set(i, "l");
            tails = true;
        }
        for (size_t i = 0; i < signs.size(); i++) {
            const Letter& letter = signs[i].letter;
            if (tails && text(i) == "l" && letter.other == twin && letter.other_confidence >= 0.002f && shape(i).known && !tailed(i)) set(i, twin);
            if (!tails && text(i) == "1" && letter.other == "l" && letter.other_confidence >= 0.05f && monospaced) set(i, "l");
        }
    }

    // An l and a capital I are one stroke in many a proportional font, but in
    // most of those the l stands as tall as b, d, h and k do, which is a little
    // more than the capitals.
    void tell_l_from_I(size_t first, size_t last) {
        std::vector<float> ascenders, capitals;
        for (size_t i = first; i < last; i++) {
            if (shape(i).known && among(text(i), "bdhk")) ascenders.push_back(stands(i));
            if (shape(i).known && among(text(i), "BDEFHKLMNPRTUVWXYZ")) capitals.push_back(stands(i));
        }
        if (ascenders.empty() || capitals.empty()) return;
        const float ascender = median(ascenders), capital = median(capitals), apart = ascender - capital;
        if (apart < std::max(0.45f, 0.025f * capital)) return;
        for (size_t i = first; i < last; i++) {
            if (!among(text(i), "lI") || !shape(i).known) continue;
            const float to_ascender = std::fabs(stands(i) - ascender), to_capital = std::fabs(stands(i) - capital);
            if (std::min(to_ascender, to_capital) <= apart / 2) set(i, to_ascender < to_capital ? "l" : "I");
        }
    }

    // How inked the middle of a letter is: the most ink half way up it, between
    // its strokes; or -1 where it is too narrow to tell.
    float middle_ink(size_t i) const {
        const Shape& s = shape(i);
        const float w = static_cast<float>(s.x2 - s.x1), h = static_cast<float>(s.y2 - s.y1);
        const int in = static_cast<int>(std::lround(0.36f * w)), down = static_cast<int>(0.38f * h);
        if (!s.known || w < 4) return -1;
        int most = 0;
        for (int y = s.y1 + down; y < s.y2 - down; y++)
            for (int x = s.x1 + in; x < s.x2 - in; x++) most = std::max(most, at(x, y));
        return static_cast<float>(most) / 255;
    }
    bool hollow(size_t i) const { return text(i) == "0" && middle_ink(i) >= 0 && middle_ink(i) < 0.2f; }

    // Whether a hollow zero is not one by the word it is in: it is before a
    // letter, in a word with no digit in it: not 100, nor E0308, nor the eth0
    // of a font that leaves its zeros empty, nor 0xf.
    bool is_no_number(size_t i) const {
        size_t first = i, last = i;
        while (first > 0 && plain(first - 1)) first--;
        while (plain(last + 1)) last++;
        for (size_t k = first; k <= last; k++)
            if (is_digit(text(k)) && !hollow(k)) return false;
        const bool prefix = among(text(i + 1), "xXbo") && (hollow(i + 2) || among(text(i + 2), "abcdefABCDEF"));
        return is_letter(text(i + 1)) && !prefix;
    }

    // Zeros and capital Os, by their middles: fonts for code put a dot or a
    // slash in the zeros, where the line or another in its font shows one.
    void tell_zeros() {
        bool marked = false;
        for (size_t i = 0; i < signs.size(); i++) {
            const bool small = heights.known && heights.bottom - static_cast<float>(shape(i).y1) < (heights.tall + heights.small) / 2;
            if (!among(text(i), "0Oo") || middle_ink(i) < 0.7f || small) continue;
            set(i, "0");
            marked = true;
        }
        {
            std::lock_guard<std::mutex> lock(fonts.mutex);
            if (marked) fonts.marked.push_back(cell);
            else marked = std::any_of(fonts.marked.begin(), fonts.marked.end(), [&](float width) { return std::fabs(width - cell) <= 0.025f * cell; });
        }
        for (size_t i = 0; i < signs.size(); i++) {
            if (!hollow(i)) continue;
            if (marked || is_no_number(i)) set(i, "O");
            else in_doubt = true;
        }
    }

    // An underscore in underlined text lies on the line under it, and is read
    // as a space, if with a thought of the underscore. (And the line makes a
    // ">" read as a "≥".)
    void find_underscores_in_an_underline() {
        for (size_t i = 1; i < signs.size(); i++) {
            const bool underlined = std::any_of(ink.rules.begin(), ink.rules.end(), [&](const Rect& rule) { return static_cast<float>(rule.x1) < middle(i) && static_cast<float>(rule.x2) > middle(i); });
            if (!underlined) continue;
            if (text(i) == "≥") set(i, ">");
            const Letter& letter = signs[i].letter;
            if (letter.text != " " || letter.other != "_" || letter.other_confidence < 0.0003f || !plain(i - 1) || !plain(i + 1) || !shape(i - 1).known || !shape(i + 1).known) continue;
            const float gap = static_cast<float>(shape(i + 1).x1 - shape(i - 1).x2) / heights.tall;
            if (gap >= 0.68f && gap <= 1.1f) set(i, "_");
        }
    }

    // A space is an empty cell, in a monospaced line. In others a gap is one
    // that was passed over beside a mark, or between letters if it is a wide one:
    // in small type a letter may be paired with the ink beside its own.
    void set_spaces() {
        for (size_t i = signs.size(); i-- > 1 && (monospaced || heights.known);) {
            const bool read = text(i) == " ";
            const size_t after = read ? i + 1 : i;
            if (after >= signs.size() || text(i - 1) == " " || !shape(i - 1).known || !shape(after).known) continue;
            const float gap = static_cast<float>(shape(after).x1 - shape(i - 1).x2);
            const bool scheme = text(i - 1) == ":" && text(after) == "/" && text(after + 1) == "/";
            const bool is_one = monospaced ? middle(after) - middle(i - 1) > 1.5f * cell && (read || gap >= 0.75f * cell)
                : read || (!scheme && gap >= (is_letter(text(i - 1)) && is_letter(text(after)) ? 0.9f : 0.6f) * heights.tall);
            if (read && !is_one) signs.erase(signs.begin() + static_cast<long>(i));
            if (!read && is_one) signs.insert(signs.begin() + static_cast<long>(i), {{" ", 1, static_cast<float>(shape(i - 1).x2) + gap / 2}, Shape{}});
        }
    }
};

}  // namespace

std::vector<Letter> proofread(const std::vector<Letter>& letters, const Ink& ink, Fonts& fonts, bool& in_doubt) {
    in_doubt = false;
    if (!ink.legible || letters.empty()) return letters;
    Proof line(letters, ink, fonts);
    std::vector<Letter> read = line.read();
    in_doubt = line.in_doubt;
    return read;
}

Queue::Queue(std::vector<int> costs, int fast) : costs(std::move(costs)), front(0), left(0), fast(fast) {
    order.resize(this->costs.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return this->costs[a] > this->costs[b]; });
    back = order.size();
    for (int cost : this->costs) left += cost;
}

bool Queue::empty() {
    std::lock_guard<std::mutex> lock(mutex);
    return front >= back;
}

int Queue::take(bool on_fast_core) {
    // A slow core takes this many times as long over a piece as a fast one.
    const int slower = 3;
    std::lock_guard<std::mutex> lock(mutex);
    if (front >= back) return -1;
    int piece;
    if (on_fast_core || fast < 1) {
        piece = order[front++];
    } else {
        piece = order[back - 1];
        if (static_cast<long>(costs[piece]) * slower >= left / fast) return -1;
        back--;
    }
    left -= costs[piece];
    return piece;
}

std::vector<Box> text_boxes(const float* map, int width, int height, const DetectOptions& options) {
    std::vector<Blob> blobs = blobs_of(width, height, [&](int x, int y) {
        float p = map[static_cast<size_t>(y) * width + x];
        return p > options.pixel ? p : 0.0f;
    });
    std::vector<Box> boxes;
    for (const Blob& b : blobs) {
        int w = b.x2 - b.x1, h = b.y2 - b.y1;
        if (std::min(w, h) < options.thinnest) continue;
        float score = static_cast<float>(b.sum / b.pixels);
        if (score < options.box) continue;
        float grow = static_cast<float>(w) * h * options.unclip / (2.0f * (w + h));
        boxes.push_back({
            std::max(b.x1 - grow, 0.0f),
            std::max(b.y1 - grow, 0.0f),
            std::min(b.x2 + grow, static_cast<float>(width)),
            std::min(b.y2 + grow, static_cast<float>(height)),
            score,
        });
    }
    return boxes;
}

std::vector<Box> join_boxes(std::vector<Box> boxes) {
    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.x1 < b.x1; });
    // Each box into the one it follows, if any, until none follows another.
    for (bool joined = true; joined;) {
        joined = false;
        for (size_t i = 0; i < boxes.size() && !joined; i++)
            for (size_t j = i + 1; j < boxes.size() && !joined; j++) {
                Box& a = boxes[i];
                const Box& b = boxes[j];
                float shorter = std::min(a.y2 - a.y1, b.y2 - b.y1), taller = std::max(a.y2 - a.y1, b.y2 - b.y1);
                float beside = std::min(a.y2, b.y2) - std::max(a.y1, b.y1);
                if (beside < 0.7f * taller || b.x1 - a.x2 > 0.5f * shorter || b.x1 < a.x1) continue;
                a = {a.x1, std::min(a.y1, b.y1), std::max(a.x2, b.x2), std::max(a.y2, b.y2), std::min(a.score, b.score)};
                boxes.erase(boxes.begin() + static_cast<long>(j));
                joined = true;
            }
    }
    // Each a little wider: the detector sees a line's letters, and may stop
    // short of a quote or a dot at an end of it. But no further than half way
    // to the box beside it.
    std::vector<Box> wide = boxes;
    for (size_t i = 0; i < boxes.size(); i++) {
        const Box& box = boxes[i];
        wide[i].x1 -= 0.35f * (box.y2 - box.y1);
        wide[i].x2 += 0.35f * (box.y2 - box.y1);
        for (const Box& other : boxes) {
            if (std::min(box.y2, other.y2) - std::max(box.y1, other.y1) < 0.3f * std::min(box.y2 - box.y1, other.y2 - other.y1)) continue;
            if (other.x1 > box.x1) wide[i].x2 = std::min(wide[i].x2, std::max((box.x2 + other.x1) / 2, box.x2));
            if (other.x1 < box.x1) wide[i].x1 = std::max(wide[i].x1, std::min((other.x2 + box.x1) / 2, box.x1));
        }
    }
    return wide;
}

std::vector<Glyph> read_glyphs(const float* output, int steps, int classes) {
    std::vector<Glyph> glyphs;
    int previous = 0;
    for (int t = 0; t < steps; t++) {
        const float* row = output + static_cast<size_t>(t) * classes;
        int best = static_cast<int>(std::max_element(row, row + classes) - row);
        if (best != 0) {
            if (best != previous) glyphs.push_back({best, 0, t, t});
            Glyph& glyph = glyphs.back();
            glyph.last = t;
            if (row[best] > glyph.confidence) {
                // The likeliest but for it and the blank.
                int other = best == 1 ? 2 : 1;
                for (int c = other + 1; c < classes; c++)
                    if (c != best && row[c] > row[other]) other = c;
                glyph.confidence = row[best];
                glyph.other = other < classes ? other : 0;
                glyph.other_confidence = other < classes ? row[other] : 0;
            }
        }
        previous = best;
    }
    return glyphs;
}

std::vector<std::vector<int>> rows_of(const std::vector<Box>& boxes) {
    std::vector<int> order(boxes.size());
    std::iota(order.begin(), order.end(), 0);
    auto middle = [&](int i) { return (boxes[i].y1 + boxes[i].y2) / 2; };
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return middle(a) < middle(b); });
    // A row is its first box: the others are measured against that one, so
    // a row does not drift down a column of text.
    std::vector<std::vector<int>> rows;
    for (int i : order) {
        bool placed = false;
        for (auto& row : rows) {
            const Box& first = boxes[row[0]];
            if (middle(i) > first.y1 && middle(i) < first.y2 && middle(row[0]) > boxes[i].y1 && middle(row[0]) < boxes[i].y2) {
                row.push_back(i);
                placed = true;
                break;
            }
        }
        if (!placed) rows.push_back({i});
    }
    for (auto& row : rows)
        std::stable_sort(row.begin(), row.end(), [&](int a, int b) { return boxes[a].x1 < boxes[b].x1; });
    return rows;
}

namespace {

void append_number(std::string& out, float value) {
    char text[32];
    int length = std::snprintf(text, sizeof text, "%.2f", static_cast<double>(value));
    // "12.50" is 12.5 and "3.00" is 3.
    while (length > 0 && text[length - 1] == '0') length--;
    if (length > 0 && text[length - 1] == '.') length--;
    out.append(text, static_cast<size_t>(length));
}

void append_string(std::string& out, const std::string& text) {
    out += '"';
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char escape[8];
                    std::snprintf(escape, sizeof escape, "\\u%04x", c);
                    out += escape;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

}  // namespace

std::string to_json(const std::vector<std::vector<Word>>& lines) {
    std::string out = "[";
    for (size_t i = 0; i < lines.size(); i++) {
        if (i > 0) out += ',';
        out += '[';
        for (size_t j = 0; j < lines[i].size(); j++) {
            const Word& word = lines[i][j];
            if (j > 0) out += ',';
            out += "{\"text\":";
            append_string(out, word.text);
            out += ",\"x\":";
            append_number(out, word.x);
            out += ",\"y\":";
            append_number(out, word.y);
            out += ",\"w\":";
            append_number(out, word.w);
            out += ",\"h\":";
            append_number(out, word.h);
            out += '}';
        }
        out += ']';
    }
    out += ']';
    return out;
}

}  // namespace wlfind
