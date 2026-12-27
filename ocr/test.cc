// The parts of wl-find-ocr that need no model: `meson test` runs them.
#include "ocr.hh"

#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace wlfind;

namespace {

int failures = 0;

struct Test {
    const char* name;
    std::function<void()> run;
};

std::vector<Test>& tests() {
    static std::vector<Test> all;
    return all;
}

struct Register {
    Register(const char* name, std::function<void()> run) { tests().push_back({name, std::move(run)}); }
};

#define TEST(name)                                         \
    static void test_##name();                             \
    static Register register_##name(#name, test_##name);   \
    static void test_##name()

template <typename A, typename B>
void expect_eq(const A& got, const B& want, const char* expression, const char* file, int line) {
    if (got == want) return;
    std::ostringstream out;
    out << file << ":" << line << ": " << expression << " is " << got << ", not " << want;
    std::fprintf(stderr, "  %s\n", out.str().c_str());
    failures++;
}

void expect_near(double got, double want, double within, const char* expression, const char* file, int line) {
    if (std::fabs(got - want) <= within) return;
    std::fprintf(stderr, "  %s:%d: %s is %g, not %g\n", file, line, expression, got, want);
    failures++;
}

#define EXPECT_EQ(got, want) expect_eq((got), (want), #got, __FILE__, __LINE__)
#define EXPECT_NEAR(got, want, within) expect_near((got), (want), (within), #got, __FILE__, __LINE__)
#define EXPECT_THROWS(expression)                                                         \
    do {                                                                                  \
        bool threw = false;                                                               \
        try {                                                                             \
            expression;                                                                   \
        } catch (const std::runtime_error&) {                                             \
            threw = true;                                                                 \
        }                                                                                 \
        if (!threw) {                                                                     \
            std::fprintf(stderr, "  %s:%d: %s did not throw\n", __FILE__, __LINE__, #expression); \
            failures++;                                                                   \
        }                                                                                 \
    } while (0)

// A pipe that holds `bytes`, closed for writing: what read_ppm reads.
int pipe_of(const std::string& bytes) {
    int ends[2];
    if (pipe(ends) != 0) throw std::runtime_error("pipe");
    if (write(ends[1], bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size())) throw std::runtime_error("write");
    close(ends[1]);
    return ends[0];
}

Image ppm(const std::string& bytes) {
    int fd = pipe_of(bytes);
    try {
        Image image = read_ppm(fd);
        close(fd);
        return image;
    } catch (...) {
        close(fd);
        throw;
    }
}

Image grey(int width, int height, std::vector<int> values) {
    Image image{width, height, {}};
    for (int v : values)
        for (int c = 0; c < 3; c++) image.data.push_back(static_cast<uint8_t>(v));
    return image;
}

// ---- read_ppm

TEST(ppm_is_read_as_grim_writes_it) {
    Image image = ppm(std::string("P6\n2 1\n255\n") + "\x01\x02\x03\x0a\x0b\x0c");
    EXPECT_EQ(image.width, 2);
    EXPECT_EQ(image.height, 1);
    EXPECT_EQ(image.data.size(), 6u);
    if (image.data.size() != 6) return;
    EXPECT_EQ(static_cast<int>(image.data[0]), 1);
    // A pixel byte that is a newline is no part of the header.
    EXPECT_EQ(static_cast<int>(image.data[3]), 10);
    EXPECT_EQ(static_cast<int>(image.data[5]), 12);
}

TEST(ppm_header_may_hold_comments_and_any_space) {
    Image image = ppm(std::string("P6 # made by hand\n1\t1\n# depth\n255\n") + "abc");
    EXPECT_EQ(image.width, 1);
    EXPECT_EQ(image.height, 1);
    EXPECT_EQ(image.data.size(), 3u);
    if (image.data.size() != 3) return;
    EXPECT_EQ(static_cast<int>(image.data[2]), static_cast<int>('c'));
}

TEST(ppm_of_another_kind_is_refused) {
    EXPECT_THROWS(ppm(std::string("P5\n1 1\n255\n") + "a"));
    EXPECT_THROWS(ppm(std::string("P6\n1 1\n65535\n") + "aabbcc"));
    EXPECT_THROWS(ppm(""));
    EXPECT_THROWS(ppm("P6\n0 0\n255\n"));
}

TEST(ppm_cut_short_is_refused) {
    EXPECT_THROWS(ppm(std::string("P6\n2 1\n255\n") + "abcde"));
}

// ---- to_planes

TEST(planes_are_blue_green_red_from_minus_one_to_one) {
    Image image{2, 1, {255, 0, 0, 0, 0, 255}};
    float planes[6] = {9, 9, 9, 9, 9, 9};
    to_planes(image, {0, 0, 2, 1}, 2, 1, planes);
    // blue: none in the red pixel, all in the blue one
    EXPECT_NEAR(planes[0], -1, 1e-6);
    EXPECT_NEAR(planes[1], 1, 1e-6);
    // green: none in either
    EXPECT_NEAR(planes[2], -1, 1e-6);
    EXPECT_NEAR(planes[3], -1, 1e-6);
    // red
    EXPECT_NEAR(planes[4], 1, 1e-6);
    EXPECT_NEAR(planes[5], -1, 1e-6);
}

TEST(planes_shrunk_average_the_pixels_they_cover) {
    Image image = grey(4, 2, {0, 40, 80, 120, 20, 60, 100, 140});
    float planes[6] = {9, 9, 9, 9, 9, 9};
    to_planes(image, {0, 0, 4, 2}, 2, 1, planes);
    // (0 + 40 + 20 + 60) / 4 = 30 and (80 + 120 + 100 + 140) / 4 = 110
    EXPECT_NEAR(planes[0], 30 / 255.0 * 2 - 1, 1e-5);
    EXPECT_NEAR(planes[1], 110 / 255.0 * 2 - 1, 1e-5);
}

TEST(planes_shrunk_by_a_fraction_weigh_pixels_by_their_share) {
    // Three pixels into two: each takes one whole pixel and half the middle one.
    Image image = grey(3, 1, {0, 90, 240});
    float planes[6] = {9, 9, 9, 9, 9, 9};
    to_planes(image, {0, 0, 3, 1}, 2, 1, planes);
    EXPECT_NEAR(planes[0], (0 + 45) / 1.5 / 255.0 * 2 - 1, 1e-5);
    EXPECT_NEAR(planes[1], (45 + 240) / 1.5 / 255.0 * 2 - 1, 1e-5);
}

TEST(planes_enlarged_interpolate_between_pixels) {
    Image image = grey(2, 1, {0, 255});
    float planes[12] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    to_planes(image, {0, 0, 2, 1}, 4, 1, planes);
    // Pixel centres at -0.25, 0.25, 0.75 and 1.25 of the two.
    EXPECT_NEAR(planes[0], -1, 1e-5);
    EXPECT_NEAR(planes[1], -0.5, 1e-5);
    EXPECT_NEAR(planes[2], 0.5, 1e-5);
    EXPECT_NEAR(planes[3], 1, 1e-5);
}

TEST(planes_come_from_the_rectangle_asked_for) {
    Image image = grey(3, 2, {10, 20, 30, 40, 50, 60});
    float planes[6] = {9, 9, 9, 9, 9, 9};
    to_planes(image, {1, 1, 3, 2}, 2, 1, planes);
    EXPECT_NEAR(planes[0], 50 / 255.0 * 2 - 1, 1e-5);
    EXPECT_NEAR(planes[1], 60 / 255.0 * 2 - 1, 1e-5);
}

TEST(planes_can_be_made_a_band_of_rows_at_a_time) {
    // Four rows into two: 15 and 35. Asked for the second alone, the first
    // is left as it was.
    Image image = grey(2, 4, {10, 10, 20, 20, 30, 30, 40, 40});
    float planes[12] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    to_planes(image, {0, 0, 2, 4}, 2, 2, planes, 1, 2);
    EXPECT_NEAR(planes[0], 9, 1e-6);
    EXPECT_NEAR(planes[1], 9, 1e-6);
    EXPECT_NEAR(planes[2], 35 / 255.0 * 2 - 1, 1e-5);
    EXPECT_NEAR(planes[3], 35 / 255.0 * 2 - 1, 1e-5);
    // ...in each of the three planes.
    EXPECT_NEAR(planes[4], 9, 1e-6);
    EXPECT_NEAR(planes[6], 35 / 255.0 * 2 - 1, 1e-5);
    EXPECT_NEAR(planes[10], 35 / 255.0 * 2 - 1, 1e-5);
}

// ---- ink_of

// An image of one colour with rectangles of others on it.
struct Patch {
    int x1, y1, x2, y2;
    int r, g, b;
};

Image painted(int width, int height, Patch ground, std::vector<Patch> patches) {
    Image image{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height * 3)};
    patches.insert(patches.begin(), {0, 0, width, height, ground.r, ground.g, ground.b});
    for (const Patch& p : patches)
        for (int y = p.y1; y < p.y2; y++)
            for (int x = p.x1; x < p.x2; x++) {
                uint8_t* at = &image.data[(static_cast<size_t>(y) * width + x) * 3];
                at[0] = static_cast<uint8_t>(p.r);
                at[1] = static_cast<uint8_t>(p.g);
                at[2] = static_cast<uint8_t>(p.b);
            }
    return image;
}

Patch shade(int v) { return {0, 0, 0, 0, v, v, v}; }

// Letters 10 apart from column `x1` to `x2`, on rows 6 to 14.
std::vector<Patch> letters_on(int x1, int x2, Patch ink) {
    std::vector<Patch> letters;
    for (int x = x1 + 2; x + 8 <= x2; x += 10) {
        letters.push_back({x, 6, x + 2, 14, ink.r, ink.g, ink.b});
        letters.push_back({x, 6, x + 6, 8, ink.r, ink.g, ink.b});
    }
    return letters;
}

std::vector<Patch> operator+(std::vector<Patch> a, const std::vector<Patch>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

int ink_at(const Ink& ink, int x, int y) { return ink.data[static_cast<size_t>(y) * ink.width + x]; }

TEST(ink_is_what_differs_from_the_ground_dark_on_light) {
    Image image = painted(12, 6, shade(240), {{4, 2, 6, 4, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 12, 6});
    EXPECT_EQ(ink.width, 12);
    EXPECT_EQ(ink.height, 6);
    EXPECT_EQ(ink.legible, true);
    EXPECT_EQ(ink.data.size(), 72u);
    if (ink.data.size() != 72) return;
    EXPECT_EQ(ink_at(ink, 4, 2), 255);
    EXPECT_EQ(ink_at(ink, 5, 3), 255);
    EXPECT_EQ(ink_at(ink, 3, 2), 0);
    EXPECT_EQ(ink_at(ink, 0, 0), 0);
}

TEST(ink_is_the_same_light_on_dark) {
    Image image = painted(12, 6, shade(20), {{4, 2, 6, 4, 220, 220, 220}});
    Ink ink = ink_of(image, {0, 0, 12, 6});
    EXPECT_EQ(ink.legible, true);
    EXPECT_EQ(ink.data.size(), 72u);
    if (ink.data.size() != 72) return;
    EXPECT_EQ(ink_at(ink, 4, 2), 255);
    EXPECT_EQ(ink_at(ink, 3, 2), 0);
}

TEST(ink_of_a_colour_as_bright_as_its_ground_still_shows) {
    // Pure blue on grey of the same lightness: only the colour differs.
    Image image = painted(12, 6, {0, 0, 0, 0, 30, 30, 30}, {{4, 2, 6, 4, 30, 30, 230}});
    Ink ink = ink_of(image, {0, 0, 12, 6});
    EXPECT_EQ(ink.legible, true);
    EXPECT_EQ(ink.data.size(), 72u);
    if (ink.data.size() != 72) return;
    EXPECT_EQ(ink_at(ink, 4, 2), 255);
    EXPECT_EQ(ink_at(ink, 7, 2), 0);
}

TEST(ink_of_a_smoothed_edge_is_part_ink) {
    // A pixel half way between the ground (240) and the ink (40).
    Image image = painted(12, 6, shade(240), {{4, 2, 6, 4, 40, 40, 40}, {6, 2, 7, 4, 140, 140, 140}});
    Ink ink = ink_of(image, {0, 0, 12, 6});
    EXPECT_EQ(ink.data.size(), 72u);
    if (ink.data.size() != 72) return;
    EXPECT_NEAR(ink_at(ink, 6, 2), 127.5, 1);
}

TEST(ink_too_faint_to_tell_is_not_legible) {
    Image image = painted(12, 6, shade(100), {{4, 2, 6, 4, 108, 108, 108}});
    EXPECT_EQ(ink_of(image, {0, 0, 12, 6}).legible, false);
    Image blank = painted(12, 6, shade(100), {});
    EXPECT_EQ(ink_of(blank, {0, 0, 12, 6}).legible, false);
}

TEST(ink_is_measured_in_the_box_asked_for) {
    // The left half is black, but the box is the right half: its ground is
    // the white there, and the black next door no part of it.
    Image image = painted(24, 6, shade(240), {{0, 0, 12, 6, 0, 0, 0}, {16, 2, 18, 4, 40, 40, 40}});
    Ink ink = ink_of(image, {12, 0, 24, 6});
    EXPECT_EQ(ink.width, 12);
    EXPECT_EQ(ink.data.size(), 72u);
    if (ink.data.size() != 72) return;
    EXPECT_EQ(ink_at(ink, 4, 2), 255);
    EXPECT_EQ(ink_at(ink, 0, 0), 0);
}

TEST(ink_of_the_lines_above_and_below_is_wiped) {
    // Four letters on rows 4 to 7, the foot of a letter above them coming in
    // from the top edge and the head of one below from the bottom edge.
    Image image = painted(30, 12, shade(240), {
        {4, 4, 8, 8, 40, 40, 40}, {10, 4, 14, 8, 40, 40, 40}, {16, 4, 20, 8, 40, 40, 40}, {22, 4, 26, 8, 40, 40, 40},
        {12, 0, 14, 2, 40, 40, 40}, {20, 10, 22, 12, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 30, 12});
    EXPECT_EQ(ink.data.size(), 360u);
    if (ink.data.size() != 360) return;
    EXPECT_EQ(ink_at(ink, 12, 0), 0);
    EXPECT_EQ(ink_at(ink, 20, 11), 0);
    EXPECT_EQ(ink_at(ink, 5, 5), 255);
    EXPECT_EQ(ink.top, 4);
    EXPECT_EQ(ink.bottom, 8);
    // The other lines' ink is on rows 0 and 1, and 10 and 11.
    EXPECT_EQ(ink.above, 2);
    EXPECT_EQ(ink.below, 10);
}

TEST(a_box_with_one_line_in_it_is_that_lines_from_top_to_bottom) {
    Image image = painted(30, 12, shade(240), {{4, 4, 8, 8, 40, 40, 40}, {10, 4, 14, 8, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 30, 12});
    EXPECT_EQ(ink.above, 0);
    EXPECT_EQ(ink.below, 12);
    // ...as is one too faint to tell.
    Ink faint = ink_of(painted(30, 12, shade(100), {}), {0, 0, 30, 12});
    EXPECT_EQ(faint.above, 0);
    EXPECT_EQ(faint.below, 12);
}

TEST(ink_of_a_dot_over_a_letter_is_kept) {
    // An "i": its stem on rows 5 to 8 and its dot on rows 2 and 3, clear of
    // the edges of the box. Beside it an "l", to row 1.
    Image image = painted(30, 12, shade(240), {{10, 5, 12, 9, 40, 40, 40}, {10, 2, 12, 4, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 30, 12});
    EXPECT_EQ(ink.data.size(), 360u);
    if (ink.data.size() != 360) return;
    EXPECT_EQ(ink_at(ink, 10, 2), 255);
    EXPECT_EQ(ink.top, 2);
    EXPECT_EQ(ink.bottom, 9);
}

TEST(ink_of_a_rule_is_wiped) {
    // Three letters, underlined: the rule is 26 pixels long, in a box 12
    // tall, which no stroke of a letter is.
    Image image = painted(30, 12, shade(240), {
        {4, 3, 8, 8, 40, 40, 40}, {10, 3, 14, 8, 40, 40, 40}, {16, 3, 20, 8, 40, 40, 40}, {2, 9, 28, 10, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 30, 12});
    EXPECT_EQ(ink.data.size(), 360u);
    if (ink.data.size() != 360) return;
    // Faint from then on: no part of a letter's shape, but not the bare
    // ground either, where a mark could only have been made up. A row of
    // underscores is such a rule.
    EXPECT_EQ(ink_at(ink, 15, 9), 64);
    EXPECT_EQ(ink_at(ink, 5, 5), 255);
    EXPECT_EQ(ink.bottom, 8);
}

TEST(ink_of_a_stroke_no_longer_than_the_box_is_tall_is_a_letters) {
    // The bar of a wide "T", 10 long in a box 12 tall.
    Image image = painted(30, 12, shade(240), {{6, 3, 16, 4, 40, 40, 40}, {10, 4, 12, 9, 40, 40, 40}});
    Ink ink = ink_of(image, {0, 0, 30, 12});
    EXPECT_EQ(ink.data.size(), 360u);
    if (ink.data.size() != 360) return;
    EXPECT_EQ(ink_at(ink, 7, 3), 255);
    EXPECT_EQ(ink.top, 3);
}

TEST(a_label_in_a_line_is_ground_for_what_is_written_on_it) {
    // Two of them, a few pixels apart, with the page above and below them; the
    // writing on the second is dim.
    std::vector<Patch> labels = {{60, 2, 110, 18, 200, 30, 40}, {114, 2, 164, 18, 20, 120, 60}};
    Image image = painted(220, 20, shade(250), labels + letters_on(0, 60, shade(30)) + letters_on(64, 108, shade(255)) + letters_on(118, 162, {0, 0, 0, 0, 90, 160, 120}) + letters_on(168, 218, shade(30)));
    Ink ink = ink_of(image, {0, 0, 220, 20});
    for (int x : {2, 42, 66, 96, 120, 150, 170, 200}) EXPECT_EQ(ink_at(ink, x, 10), 255);
    for (int x : {0, 50, 61, 64, 74, 106, 112, 116, 128, 160, 166, 208}) EXPECT_EQ(ink_at(ink, x, 10), 0);
    EXPECT_EQ(ink.top, 6);
    EXPECT_EQ(ink.bottom, 14);
    EXPECT_EQ(ink.seams.size(), 4u);
}

TEST(the_round_ends_of_a_label_are_no_ink) {
    // Its corners cut, and smoothed: half the label, half the page.
    std::vector<Patch> label = {{44, 2, 86, 18, 90, 30, 230}};
    const int rows[] = {7, 5, 3, 2};
    for (int k = 0; k < 4; k++)
        for (int x : {40 + k, 89 - k}) {
            label.push_back({x, rows[k] - 1, x + 1, 21 - rows[k], 170, 140, 240});
            label.push_back({x, rows[k], x + 1, 20 - rows[k], 90, 30, 230});
        }
    Ink ink = ink_of(painted(130, 20, shade(250), label + letters_on(46, 86, shade(255))), {0, 0, 130, 20});
    EXPECT_EQ(ink_columns(ink).size(), 4u);
}

TEST(a_shade_only_a_little_off_the_ground_is_no_ground_of_its_own) {
    // The line the cursor is on, half way along it.
    std::vector<Patch> tint = {{100, 0, 200, 20, 42, 42, 42}};
    Ink ink = ink_of(painted(200, 20, shade(30), tint + letters_on(0, 200, shade(220))), {0, 0, 200, 20});
    for (int x : {2, 52, 102, 152}) EXPECT_EQ(ink_at(ink, x, 10), 255);
    EXPECT_EQ(ink.seams.size(), 0u);
}

TEST(ink_of_a_long_arrow_through_the_middle_of_a_line_is_no_rule) {
    // "-->" as one arrow, longer than its box is tall.
    Image arrow = painted(160, 40, shade(240), {{10, 19, 66, 21, 40, 40, 40}, {60, 14, 63, 26, 40, 40, 40}, {80, 10, 95, 28, 40, 40, 40}});
    EXPECT_EQ(ink_at(ink_of(arrow, {0, 0, 160, 40}), 30, 19), 255);
    // A line through all of the text is one.
    Image struck = painted(160, 40, shade(240), {{10, 19, 150, 21, 40, 40, 40}, {20, 10, 35, 28, 40, 40, 40}, {80, 10, 95, 28, 40, 40, 40}});
    EXPECT_EQ(ink_at(ink_of(struck, {0, 0, 160, 40}), 60, 19), 64);
}

TEST(what_is_left_of_a_rule_beside_a_letter_that_hangs_through_it_is_wiped_too) {
    // An underline from 10 to 104, broken where a "g" hangs down through it;
    // the bit of it after the g is no longer than a letter is wide.
    Ink ink = ink_of(painted(120, 40, shade(240), {{10, 10, 30, 28, 40, 40, 40}, {40, 10, 60, 28, 40, 40, 40}, {10, 32, 78, 34, 40, 40, 40},
        {80, 14, 90, 36, 40, 40, 40}, {92, 32, 104, 34, 40, 40, 40}}), {0, 0, 120, 40});
    EXPECT_EQ(ink_at(ink, 98, 33), 64);
    EXPECT_EQ(ink_at(ink, 85, 32), 255);
    EXPECT_EQ(ink.rules.size(), 1u);
    if (ink.rules.size() == 1) EXPECT_EQ(ink.rules[0].x2, 104);
}

// ---- ink_columns

// Ink with rectangles of one strength each on it.
struct Dab {
    int x1, y1, x2, y2;
    int ink;
};

void draw(Ink& ink, const std::vector<Dab>& dabs) {
    for (const Dab& d : dabs)
        for (int y = d.y1; y < d.y2; y++)
            for (int x = d.x1; x < d.x2; x++) ink.data[static_cast<size_t>(y) * ink.width + x] = static_cast<uint8_t>(d.ink);
}

Ink ink_with(int width, int height, std::vector<Dab> dabs) {
    Ink ink{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * height, 0), true};
    draw(ink, dabs);
    return ink;
}

std::string spans_as_text(const std::vector<Span>& spans) {
    std::string text;
    for (const Span& s : spans) text += std::to_string(s.x1) + "-" + std::to_string(s.x2) + " ";
    return text;
}

TEST(columns_of_ink_are_runs_with_gaps_between) {
    // Two letters, and a third that starts in the first column.
    Ink ink = ink_with(20, 8, {{0, 1, 3, 7, 255}, {5, 2, 9, 6, 255}, {12, 0, 13, 8, 255}});
    EXPECT_EQ(spans_as_text(ink_columns(ink)), std::string("0-3 5-9 12-13 "));
}

TEST(columns_take_ink_that_is_at_least_half_there) {
    // The faint column (100 of 255) is a gap, the stronger one (140) is ink.
    Ink ink = ink_with(20, 8, {{2, 1, 4, 7, 255}, {4, 1, 5, 7, 100}, {8, 1, 9, 7, 140}});
    EXPECT_EQ(spans_as_text(ink_columns(ink)), std::string("2-4 8-9 "));
}

TEST(columns_of_no_ink_are_none) { EXPECT_EQ(ink_columns(ink_with(20, 8, {})).size(), 0u); }

// ---- join_pieces

std::string letters_as_text(const std::vector<Letter>& letters) {
    std::string text;
    for (const Letter& l : letters) text += l.text;
    return text;
}

// `text` as letters 10 apart, the first at `from`.
std::vector<Letter> read_as(const std::string& text, float from) {
    std::vector<Letter> letters;
    for (size_t i = 0; i < text.size(); i++) letters.push_back({std::string(1, text[i]), 1, from + 10 * static_cast<float>(i)});
    return letters;
}

TEST(pieces_are_sewn_where_they_agree) {
    // "abcdefgh", cut at 40 and read 20 past it either way: "abcdef" and
    // "cdefgh". Every letter once.
    auto joined = join_pieces({read_as("abcdef", 5), read_as("cdefgh", 25)}, {40}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefgh"));
}

TEST(pieces_agree_on_a_letter_they_place_a_little_apart) {
    // The second piece has every letter 4 further along than the first.
    auto joined = join_pieces({read_as("abcdef", 5), read_as("cdefgh", 29)}, {40}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefgh"));
}

TEST(a_run_of_one_letter_is_sewn_by_where_its_letters_are) {
    // "abllllcd": the four l are alike, and only their places say which of
    // one piece is which of the other.
    auto joined = join_pieces({read_as("abllll", 5), read_as("llllcd", 25)}, {40}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abllllcd"));
}

TEST(a_letter_cut_through_at_the_end_of_a_piece_is_the_other_pieces_to_read) {
    // Each piece ends in the middle of a letter, and misreads it: "abcdet"
    // for abcdef, and "odefgh" for cdefgh. They agree on "de".
    auto joined = join_pieces({read_as("abcdet", 5), read_as("odefgh", 25)}, {40}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefgh"));
}

TEST(a_space_at_a_cut_is_one_space) {
    // "ab cd", cut at the space: "ab c" and "b cd".
    auto joined = join_pieces({read_as("ab c", 5), read_as("b cd", 15)}, {25}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("ab cd"));
}

TEST(a_space_alone_is_nothing_to_sew_at) {
    // "a > b" cut at the ">": each piece has a space, but not the same one,
    // and a space is alike wherever it is. Only the ">" is in both.
    std::vector<std::vector<Letter>> pieces = {
        {{"a", 1, 5}, {" ", 1, 13}, {">", 1, 25}},
        {{">", 1, 25}, {" ", 1, 35}, {"b", 1, 45}}};
    EXPECT_EQ(letters_as_text(join_pieces(pieces, {24}, 10)), std::string("a > b"));
}

TEST(a_letter_two_pieces_read_differently_is_kept_once) {
    // "abc", a letter one piece took for an x at 42 and the other for a y
    // at 38, then "fgh": cut at 40, each has it on the other's side. It is
    // one letter, as its side of the cut has it.
    std::vector<std::vector<Letter>> pieces = {
        {{"a", 1, 5}, {"b", 1, 15}, {"c", 1, 25}, {"x", 1, 42}},
        {{"y", 1, 38}, {"f", 1, 55}, {"g", 1, 65}, {"h", 1, 75}}};
    EXPECT_EQ(letters_as_text(join_pieces(pieces, {40}, 20)), std::string("abcyfgh"));
}

TEST(what_only_one_piece_read_is_kept) {
    // The middle piece read nothing at all. What its neighbours read of it,
    // past their cuts, is all there is: "abcdef" and "ghijkl".
    auto joined = join_pieces({read_as("abcdef", 5), {}, read_as("ghijkl", 65)}, {40, 80}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefghijkl"));
}

TEST(pieces_with_a_blank_between_them_are_words_apart) {
    auto joined = join_pieces({read_as("ab", 5), read_as("cd", 95)}, {55}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("ab cd"));
    // The space is at the cut.
    if (joined.size() == 5) EXPECT_NEAR(joined[2].middle, 55, 1e-6);
}

TEST(pieces_side_by_side_that_agree_on_nothing_are_one_word) {
    // Read with no reach at all: "abcd" and "efgh", 10 apart throughout.
    auto joined = join_pieces({read_as("abcd", 5), read_as("efgh", 45)}, {40}, 0);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefgh"));
}

TEST(a_line_in_three_pieces_is_sewn_twice) {
    auto joined = join_pieces({read_as("abcdef", 5), read_as("cdefghij", 25), read_as("ghijkl", 65)}, {40, 80}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("abcdefghijkl"));
}

TEST(a_line_starts_and_ends_on_a_letter) {
    EXPECT_EQ(letters_as_text(join_pieces({read_as(" a ", 5)}, {}, 20)), std::string("a"));
}

TEST(pieces_with_nothing_read_in_them_leave_no_spaces) {
    auto joined = join_pieces({read_as("a", 5), {}, read_as("b", 145)}, {50, 100}, 20);
    EXPECT_EQ(letters_as_text(joined), std::string("a b"));
}

// ---- words_of
std::string words_as_text(const std::vector<Word>& words) {
    std::ostringstream out;
    for (const Word& w : words) out << w.text << "@" << w.x << "," << w.y << " " << w.w << "x" << w.h << " ";
    return out.str();
}

TEST(a_word_is_boxed_by_the_ink_of_its_letters) {
    // "abc de": letters 8 wide and 2 apart on rows 4 to 15, the words 12
    // apart. The recogniser has their middles a few pixels out.
    Ink ink = ink_with(100, 20, {{10, 4, 18, 16, 255}, {20, 4, 28, 16, 255}, {30, 4, 38, 16, 255}, {50, 4, 58, 16, 255}, {60, 4, 68, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"a", 1, 16}, {"b", 1, 23}, {"c", 1, 31}, {" ", 1, 44}, {"d", 1, 56}, {"e", 1, 62}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("abc@10,4 28x12 de@50,4 18x12 "));
}

TEST(a_letter_in_two_strokes_is_boxed_whole) {
    // A double quote before a letter: two strokes 2 wide and 2 apart, the
    // recogniser's middle between them.
    Ink ink = ink_with(60, 20, {{10, 4, 12, 8, 255}, {14, 4, 16, 8, 255}, {20, 4, 28, 16, 255}, {30, 4, 38, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"\"", 1, 13}, {"a", 1, 24}, {"b", 1, 34}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("\"ab@10,4 28x12 "));
}

TEST(a_word_ends_at_the_gap_before_the_next_wherever_its_last_letter_was_put) {
    // "ab, cd": the comma is 2 wide, at 30, and the recogniser has it at 36,
    // past its own ink. The words still part at the gap between them, from
    // 32 to 46.
    Ink ink = ink_with(100, 20, {{10, 4, 18, 16, 255}, {20, 4, 28, 16, 255}, {30, 12, 32, 18, 255}, {46, 4, 54, 16, 255}, {56, 4, 64, 16, 255}});
    ink.top = 4;
    ink.bottom = 18;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {",", 1, 36}, {" ", 1, 41}, {"c", 1, 50}, {"d", 1, 60}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("ab,@10,4 22x14 cd@46,4 18x14 "));
}

TEST(a_line_ends_at_the_ink_of_its_last_letter_wherever_that_was_put) {
    // "ab." with the full stop at 30, read at 36.
    Ink ink = ink_with(100, 20, {{10, 4, 18, 16, 255}, {20, 4, 28, 16, 255}, {30, 14, 32, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {".", 1, 36}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("ab.@10,4 22x12 "));
}

TEST(a_word_with_no_ink_of_its_own_is_boxed_by_where_its_letters_are) {
    // "ab , cd" as the recogniser has it, the comma against the b on the
    // screen: no gap parts it from "ab", and the one after it is the same gap
    // that parts "ab," from "cd". The comma is where it was read, 10 wide
    // as the letters are apart, not from one side of that gap back to the
    // other.
    Ink ink = ink_with(100, 20, {{10, 4, 18, 16, 255}, {20, 4, 28, 16, 255}, {28, 12, 30, 18, 255}, {46, 4, 54, 16, 255}, {56, 4, 64, 16, 255}});
    ink.top = 4;
    ink.bottom = 18;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {" ", 1, 27}, {",", 1, 29}, {" ", 1, 38}, {"c", 1, 50}, {"d", 1, 60}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("ab@10,4 20x14 ,@24,4 10x14 cd@46,4 18x14 "));
}

TEST(a_word_is_boxed_inside_its_line_wherever_its_letters_were_put) {
    // A mark read past the end of the line, 100 wide: its box ends with the
    // line, and is never the wrong way round.
    Ink ink = ink_with(100, 20, {{10, 4, 18, 16, 255}, {20, 4, 28, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {" ", 1, 60}, {",", 1, 120}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("ab@10,4 18x12 ,@100,4 0x12 "));
}

TEST(a_word_with_no_ink_to_go_by_is_boxed_by_where_its_letters_are) {
    // Letters 10 apart: half a letter beyond the first and the last.
    Ink ink = ink_with(100, 20, {});
    ink.legible = false;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {"c", 1, 34}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("abc@9,0 30x20 "));
}

TEST(a_word_whose_ink_runs_on_past_it_is_boxed_by_where_its_letters_are) {
    // Ink from one side of the line to the other, as under a highlight the
    // ground was not taken for: the ink says nothing of where a word ends.
    Ink ink = ink_with(100, 20, {{0, 4, 100, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"a", 1, 14}, {"b", 1, 24}, {"c", 1, 34}, {" ", 1, 44}, {"d", 1, 54}, {"e", 1, 64}};
    EXPECT_EQ(words_as_text(words_of(letters, ink)), std::string("abc@9,4 30x12 de@49,4 20x12 "));
}

TEST(words_of_no_letters_are_none) {
    EXPECT_EQ(words_of({}, ink_with(10, 10, {})).size(), 0u);
    EXPECT_EQ(words_of({{" ", 1, 5}}, ink_with(10, 10, {})).size(), 0u);
}

// ---- proofread

// A line as typed in a monospaced font and as read: a cell every 12 pixels,
// `read[i]` the letter read in cell i ('_' for none) and `drawn[i]` what is
// there: 's' a small letter and 'T' a tall one (solid, 8 wide, on rows 8 or
// 4 to 15), 'o' a small ring and 'O' a tall one, '0' a tall ring with a dot
// in it, '|' a bare stroke from row 1 to 19, '`' a small stroke at the top
// that slants down from the left and '\'' an upright one, 'f' a faint mark
// there, 'B' a block the whole height of the box, '_' a stroke under the
// whole cell, below the letters, and 'n' one no wider than a letter, 'u' a
// small letter with a stroke under it, '-' a stroke across the whole cell, '1'
// and 'l' a stem with a foot on either side and to the right only, and '.'
// nothing. In `read`, '=' is an underscore read there.
struct Typed {
    Ink ink;
    std::vector<Letter> letters;
};

Typed typed(const std::string& read, const std::string& drawn) {
    std::vector<Dab> dabs;
    std::vector<Letter> letters;
    for (size_t i = 0; i < drawn.size(); i++) {
        int x = static_cast<int>(i) * 12 + 2;
        auto ring = [&](int top) {
            dabs.push_back({x, top, x + 8, top + 2, 255});
            dabs.push_back({x, 14, x + 8, 16, 255});
            dabs.push_back({x, top, x + 2, 16, 255});
            dabs.push_back({x + 6, top, x + 8, 16, 255});
        };
        switch (drawn[i]) {
            case 's': dabs.push_back({x, 8, x + 8, 16, 255}); break;
            case 'T': dabs.push_back({x, 4, x + 8, 16, 255}); break;
            case 'o': ring(8); break;
            case 'O': ring(4); break;
            case '0':
                ring(4);
                dabs.push_back({x + 3, 9, x + 5, 11, 255});
                break;
            case '1':
            case 'l':
                dabs.push_back({x, 4, x + 5, 6, 255});
                dabs.push_back({x + 3, 4, x + 5, 16, 255});
                dabs.push_back({drawn[i] == 'l' ? x + 3 : x, 14, x + 8, 16, 255});
                break;
            case '|': dabs.push_back({x + 3, 1, x + 5, 20, 255}); break;
            case '`':
                for (int k = 0; k < 4; k++) dabs.push_back({x + 2 + k, 3 + k, x + 3 + k, 4 + k, 255});
                break;
            case '\'': dabs.push_back({x + 3, 3, x + 5, 7, 255}); break;
            case 'f': dabs.push_back({x + 3, 3, x + 5, 7, 100}); break;
            case 'B': dabs.push_back({x, 0, x + 8, 22, 255}); break;
            case '_': dabs.push_back({x - 2, 17, x + 10, 19, 255}); break;
            case 'n': dabs.push_back({x, 17, x + 8, 19, 255}); break;
            case '-': dabs.push_back({x - 2, 10, x + 10, 12, 255}); break;
            case 'u':
                dabs.push_back({x, 8, x + 8, 16, 255});
                dabs.push_back({x - 2, 17, x + 10, 19, 255});
                break;
            default: break;
        }
        if (read[i] != '_') letters.push_back({std::string(1, read[i] == '=' ? '_' : read[i]), 1, static_cast<float>(x + 4)});
    }
    Typed line{ink_with(static_cast<int>(drawn.size()) * 12 + 4, 22, dabs), letters};
    line.ink.top = 1;
    line.ink.bottom = 20;
    return line;
}

std::string proofread_as_text(const std::vector<Letter>& letters, const Ink& ink) {
    Fonts fonts;
    bool in_doubt;
    return letters_as_text(proofread(letters, ink, fonts, in_doubt));
}

std::string proofread_as_text(const std::string& read, const std::string& drawn) {
    Typed line = typed(read, drawn);
    return proofread_as_text(line.letters, line.ink);
}

TEST(a_letter_as_tall_as_the_capitals_is_a_capital) {
    EXPECT_EQ(proofread_as_text("abcdefghs", "sTsTsTsTT"), std::string("abcdefghS"));
    EXPECT_EQ(proofread_as_text("abcdefghcosuvwxz", "sTsTsTsTTOTTTTTT"), std::string("abcdefghCOSUVWXZ"));
}

TEST(a_capital_no_taller_than_the_small_letters_is_a_small_one) {
    EXPECT_EQ(proofread_as_text("abS", "sTs"), std::string("abs"));
    EXPECT_EQ(proofread_as_text("abCOSUVWXZ", "sTssssssss"), std::string("abcosuvwxz"));
}

TEST(in_small_type_a_letter_and_its_capital_are_not_told_apart_by_height) {
    // "DbaV", the capitals 8 pixels tall, and the top of the V too faint.
    Ink ink = ink_with(34, 16, {{2, 4, 8, 12, 255}, {10, 4, 15, 12, 255}, {17, 6, 22, 12, 255}, {24, 6, 30, 12, 255}});
    ink.top = 4;
    ink.bottom = 12;
    EXPECT_EQ(proofread_as_text({{"D", 1, 5}, {"b", 1, 12.5f}, {"a", 1, 19.5f}, {"V", 1, 27}}, ink), std::string("DbaV"));
}

TEST(a_letter_and_its_capital_of_two_shapes_are_told_apart_by_the_recogniser) {
    // An "m" as tall as a capital is still what was read: "M" is another
    // shape, which the recogniser would have seen.
    EXPECT_EQ(proofread_as_text("abm", "sTT"), std::string("abm"));
    EXPECT_EQ(proofread_as_text("abM", "sTs"), std::string("abM"));
}

TEST(ink_taller_than_any_letter_is_not_a_letters_height) {
    // The end of a button, or an icon, in one blob with the last letter:
    // nearly twice as tall as the capitals. The "x" is no capital for it.
    EXPECT_EQ(proofread_as_text("abx", "sTB"), std::string("abx"));
}

TEST(with_nothing_to_measure_it_against_a_letter_stays_as_read) {
    // No letter here is surely small or surely tall.
    EXPECT_EQ(proofread_as_text("so", "Ts"), std::string("so"));
    EXPECT_EQ(proofread_as_text("SO", "sT"), std::string("SO"));
}

TEST(with_only_capitals_to_measure_against_small_letters_are_three_quarters_as_tall) {
    // "B" is 12 tall. An "s" 8 tall is a small letter, and one 12 tall a
    // capital.
    EXPECT_EQ(proofread_as_text("BDEFGHS", "TTTTTTs"), std::string("BDEFGHs"));
    EXPECT_EQ(proofread_as_text("BDEFGHs", "TTTTTTT"), std::string("BDEFGHS"));
}

TEST(with_only_small_letters_to_measure_against_capitals_are_a_third_taller) {
    EXPECT_EQ(proofread_as_text("aegmnas", "ssssssT"), std::string("aegmnaS"));
    EXPECT_EQ(proofread_as_text("aegmnaS", "sssssss"), std::string("aegmnas"));
}

TEST(a_letter_that_touches_the_next_stays_as_read) {
    // "as" in one blob: neither has a height of its own.
    Ink ink = ink_with(60, 22, {{2, 8, 10, 16, 255}, {14, 4, 22, 16, 255}, {26, 4, 46, 16, 255}});
    ink.top = 4;
    ink.bottom = 16;
    std::vector<Letter> letters = {{"a", 1, 6}, {"b", 1, 18}, {"s", 1, 31}, {"s", 1, 41}};
    EXPECT_EQ(proofread_as_text(letters, ink), std::string("abss"));
}

TEST(in_a_monospaced_line_a_zero_with_an_empty_middle_before_a_letter_is_an_O) {
    EXPECT_EQ(proofread_as_text("abcdefghnix0s", "sTsTsTsTsssOs"), std::string("abcdefghnixOs"));
    EXPECT_EQ(proofread_as_text("abcdefgh 0cr", "sTsTsTsT.Oss"), std::string("abcdefgh Ocr"));
}

TEST(a_zero_of_four_pixels_may_have_an_empty_middle) {
    const std::string read = "abcdefghnix0s";
    std::vector<Dab> dabs;
    std::vector<Letter> letters;
    for (size_t i = 0; i < read.size(); i++) {
        const int x = 6 * static_cast<int>(i) + 1, top = std::string("bdfh0").find(read[i]) == std::string::npos ? 7 : 5;
        letters.push_back({read.substr(i, 1), 1, static_cast<float>(x + 2)});
        if (read[i] != '0') dabs.push_back({x, top, x + 4, 12, 255});
        else for (const Dab& side : {Dab{x, 5, x + 4, 6, 255}, Dab{x, 11, x + 4, 12, 255}, Dab{x, 5, x + 1, 12, 255}, Dab{x + 3, 5, x + 4, 12, 255}}) dabs.push_back(side);
    }
    Ink ink = ink_with(80, 16, dabs);
    ink.top = 5;
    ink.bottom = 12;
    EXPECT_EQ(proofread_as_text(letters, ink), std::string("abcdefghnixOs"));
}

TEST(a_zero_with_an_empty_middle_at_the_end_of_a_word_stays_unless_the_line_marks_its_zeros) {
    // "eth0", in a font that may leave its zeros empty.
    EXPECT_EQ(proofread_as_text("abcdefgh[inf0]", "sTsTsTsTTssTOT"), std::string("abcdefgh[inf0]"));
    // With a dotted zero further along the line, the empty one is an O.
    EXPECT_EQ(proofread_as_text("abcdefgh[inf0] 10", "sTsTsTsTTssTOT.T0"), std::string("abcdefgh[infO] 10"));
}

TEST(a_small_zero_among_digits_stays_a_zero) {
    // Old-style figures: a zero no taller than the small letters, in 2010.
    EXPECT_EQ(proofread_as_text("abcdefgh2010", "sTsTsTsTToTo"), std::string("abcdefgh2010"));
}

TEST(a_zero_with_an_empty_middle_in_a_number_stays_a_zero) {
    // A font that does not mark its zero: this may be 100, v0.1 or 0xf.
    EXPECT_EQ(proofread_as_text("abcdefgh100", "sTsTsTsTTOO"), std::string("abcdefgh100"));
    EXPECT_EQ(proofread_as_text("abcdefghv0.1", "sTsTsTsTsOsT"), std::string("abcdefghv0.1"));
    EXPECT_EQ(proofread_as_text("abcdefgh 0xf", "sTsTsTsT.OsT"), std::string("abcdefgh 0xf"));
}

TEST(where_a_line_marks_its_zeros_an_empty_one_is_an_O_whatever_is_beside_it) {
    // The first zero has a dot in it, so this font marks them: the second,
    // without, is an O though it is beside a digit.
    EXPECT_EQ(proofread_as_text("abcdefgh0 10", "sTsTsTsT0.TO"), std::string("abcdefgh0 1O"));
}

TEST(an_O_with_an_inked_middle_in_a_monospaced_line_is_a_zero) {
    EXPECT_EQ(proofread_as_text("abcdefgh1O", "sTsTsTsTT0"), std::string("abcdefgh10"));
    EXPECT_EQ(proofread_as_text("abcdefgh1o", "sTsTsTsTT0"), std::string("abcdefgh10"));
    // In small type, that of an O is no longer clear of its strokes.
    Typed line = typed("abcdefghnixOs", "sTsTsTsTsssOs");
    draw(line.ink, {{137, 9, 139, 11, 150}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdefghnixOs"));
}

TEST(a_small_ring_is_an_o_whatever_it_was_read_as) {
    EXPECT_EQ(proofread_as_text("abcdefghf0o", "sTsTsTsTTos"), std::string("abcdefghfoo"));
}

TEST(in_a_line_that_is_not_monospaced_a_zero_stays_as_read) {
    // Letters 9 and 13 apart, by turns.
    std::vector<Dab> dabs;
    std::vector<Letter> letters;
    int x = 2;
    const std::string read = "abcdefghnix0s";
    for (size_t i = 0; i < read.size(); i++) {
        if (read[i] == '0') {
            for (const Dab& d : std::vector<Dab>{{x, 4, x + 8, 6, 255}, {x, 14, x + 8, 16, 255}, {x, 4, x + 2, 16, 255}, {x + 6, 4, x + 8, 16, 255}}) dabs.push_back(d);
        } else {
            dabs.push_back({x, std::string("bdfh").find(read[i]) == std::string::npos ? 8 : 4, x + 8, 16, 255});
        }
        letters.push_back({std::string(1, read[i]), 1, static_cast<float>(x + 4)});
        x += i % 2 ? 13 : 9;
    }
    Ink ink = ink_with(x + 10, 22, dabs);
    ink.top = 4;
    ink.bottom = 16;
    EXPECT_EQ(proofread_as_text(letters, ink), read);
}

TEST(a_mark_with_no_ink_was_made_up_if_the_recogniser_was_not_sure_of_it) {
    Typed line = typed("ab.cd", "sT.sT");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("ab.cd"));
    line.letters[2].confidence = 0.5f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("ab cd"));
    // And so was an underscore, but where a line under the text may hold it.
    line = typed("ab=cd", "sT.sT");
    line.letters[2].confidence = 0.5f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("ab cd"));
    line.ink.rules.push_back({0, 17, line.ink.width, 19});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("ab_cd"));
    // Nor does it take the next letter's: "wgg4j", as it was read off a screen.
    Ink ink = ink_with(90, 36, {{3, 14, 19, 30, 255}, {22, 14, 35, 35, 255}, {40, 14, 52, 35, 255}, {57, 9, 69, 30, 255}, {75, 7, 86, 35, 255}});
    ink.top = 7;
    ink.bottom = 35;
    EXPECT_EQ(proofread_as_text({{"w", 1, 12.2f}, {"g", 1, 31.4f}, {".", 0.5f, 44.2f}, {"g", 1, 50.6f}, {"4", 1, 69.8f}, {"j", 1, 82.6f}}, ink), std::string("wgg4j"));
}

TEST(a_faint_mark_is_still_a_mark) {
    // Too faint to count as ink where letters are measured, but there.
    EXPECT_EQ(proofread_as_text("ab'cd", "sTfsT"), std::string("ab'cd"));
}

TEST(a_letter_read_where_there_is_no_ink_stays) {
    // Only marks are made up out of nothing; a letter with no ink under
    // where it was put has its ink somewhere near.
    EXPECT_EQ(proofread_as_text("abxcd", "sT.sT"), std::string("abxcd"));
}

TEST(in_a_monospaced_line_a_bare_stroke_through_the_line_is_a_pipe) {
    EXPECT_EQ(proofread_as_text("abcdefgh I ij", "sTsTsTsT.|.ss"), std::string("abcdefgh | ij"));
    EXPECT_EQ(proofread_as_text("abcdefgh l ij", "sTsTsTsT.|.ss"), std::string("abcdefgh | ij"));
    // An I with serifs is as wide as any letter.
    EXPECT_EQ(proofread_as_text("abcdefgh I ij", "sTsTsTsT.T.ss"), std::string("abcdefgh I ij"));
}

TEST(in_a_monospaced_line_a_small_stroke_slanting_down_from_the_left_is_a_backtick) {
    // Read as an apostrophe, or an accent.
    EXPECT_EQ(proofread_as_text("abcdefgh 'ab", "sTsTsTsT.`sT"), std::string("abcdefgh `ab"));
    Typed accent = typed("abcdefgh 'ab", "sTsTsTsT.`sT");
    accent.letters[9].text = "\xc2\xb4";
    EXPECT_EQ(proofread_as_text(accent.letters, accent.ink), std::string("abcdefgh `ab"));
    // An upright one is the apostrophe it was read as.
    EXPECT_EQ(proofread_as_text("abcdefgh 'ab", "sTsTsTsT.'sT"), std::string("abcdefgh 'ab"));
}

TEST(a_backtick_that_was_not_read_at_all_is_one_all_the_same) {
    // Nothing read in the cells before and after "ab": "`ab`".
    EXPECT_EQ(proofread_as_text("abcdefgh __ab_", "sTsTsTsT..`sT`"), std::string("abcdefgh `ab`"));
    // Ink that no letter was read at is otherwise left alone.
    EXPECT_EQ(proofread_as_text("abcdefgh __ab_", "sTsTsTsT..'sT'"), std::string("abcdefgh ab"));
}

TEST(in_a_monospaced_line_a_stroke_under_several_cells_is_as_many_underscores) {
    // Underscores side by side run into one stroke, which is read as one
    // underscore, or not at all.
    EXPECT_EQ(proofread_as_text("abcdefghij x=_y", "sTsTsTsTss.s__s"), std::string("abcdefghij x__y"));
    EXPECT_EQ(proofread_as_text("abcdefghij x___y", "sTsTsTsTss.s___s"), std::string("abcdefghij x___y"));
    // One is one.
    EXPECT_EQ(proofread_as_text("abcdefghij x=y", "sTsTsTsTss.s_s"), std::string("abcdefghij x_y"));
    // The letter that one touches is no part of it.
    Typed line = typed("abcdefghij x=y", "sTsTsTsTss.s_s");
    draw(line.ink, {{136, 16, 145, 17, 255}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdefghij x_y"));
    // In a font whose underscores do not touch, each is a stroke of its own,
    // and the one in the middle here was not read.
    EXPECT_EQ(proofread_as_text("abcdefghij x=_=y", "sTsTsTsTss.snnns"), std::string("abcdefghij x___y"));
}

TEST(a_stroke_that_goes_on_under_the_letters_is_an_underline_not_underscores) {
    // "ab cd", underlined: the stroke under the space is no underscore.
    EXPECT_EQ(proofread_as_text("abcdefghij ab cd", "sTsTsTsTss.uu_uu"), std::string("abcdefghij ab cd"));
}

TEST(ink_that_was_not_read_is_no_mark_in_a_letters_own_cell_nor_far_from_any) {
    // A dot in the next cell is one, and in the cell of the j a bit of that.
    auto dot_at = [](int x) {
        Typed line = typed("abcdefghij____", "sTsTsTsTss....");
        draw(line.ink, {{x, 14, x + 2, 16, 255}});
        return proofread_as_text(line.letters, line.ink);
    };
    EXPECT_EQ(dot_at(125), std::string("abcdefghij."));
    EXPECT_EQ(dot_at(120), std::string("abcdefghij"));
    EXPECT_EQ(dot_at(161), std::string("abcdefghij"));
}

TEST(letters_that_touch_keep_their_heights_to_themselves) {
    // "ls" in one blob, which is as tall as the l.
    Typed line = typed("abcdefghls", "sTsTsTsTTs");
    draw(line.ink, {{98, 4, 118, 16, 255}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdefghls"));
}

TEST(in_a_monospaced_line_letters_a_cell_apart_have_a_space_between_them) {
    // Nothing was read in the ninth cell, which is empty.
    EXPECT_EQ(proofread_as_text("abcdefgh_ij", "sTsTsTsT.ss"), std::string("abcdefgh ij"));
    // Letters in cells side by side have none, though one was read.
    Typed line = typed("abcdefghij", "sTsTsTsTss");
    line.letters.insert(line.letters.begin() + 4, {" ", 1, 48});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdefghij"));
}

TEST(an_O_is_told_from_a_zero_by_the_zeros_of_other_lines_in_the_font) {
    // "O2", with no zero on its line to go by.
    Typed line = typed("abcdefgh02", "sTsTsTsTOT"), marked = typed("abcdefgh10", "sTsTsTsTT0");
    Fonts fonts;
    bool in_doubt;
    EXPECT_EQ(letters_as_text(proofread(line.letters, line.ink, fonts, in_doubt)), std::string("abcdefgh02"));
    EXPECT_EQ(in_doubt, true);
    // A line in a wider font says nothing of this one.
    fonts.marked.push_back(15);
    EXPECT_EQ(letters_as_text(proofread(line.letters, line.ink, fonts, in_doubt)), std::string("abcdefgh02"));
    proofread(marked.letters, marked.ink, fonts, in_doubt);
    EXPECT_EQ(in_doubt, false);
    EXPECT_EQ(letters_as_text(proofread(line.letters, line.ink, fonts, in_doubt)), std::string("abcdefghO2"));
    EXPECT_EQ(in_doubt, false);
}

TEST(in_a_monospaced_line_a_1_that_may_well_have_been_an_l_is_one) {
    // Where an l stands on a slab, "pull" was read "pul1".
    Typed line = typed("fetch pul1 45152", "TsTsT.ssTT.TTTTT");
    line.letters[9].other = "l";
    line.letters[9].other_confidence = 0.4f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("fetch pull 45152"));
    line.letters[9].other_confidence = 0.01f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("fetch pul1 45152"));
}

TEST(in_a_monospaced_line_an_l_may_have_a_foot_to_the_right_only) {
    Typed line = typed("abcdef 1111", "sTsTsT.1l1l");
    line.letters[7].other = "l";
    line.letters[7].other_confidence = 0.4f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdef 1l1l"));
    // One with a foot on either side is a 1 there, if the recogniser thought
    // of that.
    line = typed("abcdef llll", "sTsTsT.1l1l");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdef llll"));
    line.letters[7].other = "1";
    line.letters[7].other_confidence = 0.01f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abcdef 1lll"));
}

// What is made of `signs`, read on one stroke across so many cells of a line.
std::string on_a_stroke(const std::vector<std::string>& signs, size_t cells) {
    Typed line = typed("abcdef" + std::string(cells, '_') + "ghij", "sTsTsT" + std::string(cells, '-') + "sTTT");
    const float each = 12 * static_cast<float>(cells) / static_cast<float>(signs.size());
    for (size_t k = signs.size(); k-- > 0;) line.letters.insert(line.letters.begin() + 6, {signs[k], 1, 72 + (static_cast<float>(k) + 0.5f) * each});
    const std::string text = proofread_as_text(line.letters, line.ink);
    return text.substr(6, text.size() - 10);
}

TEST(a_sign_across_a_few_cells_is_what_was_typed_in_them) {
    // Fonts for code draw "->" as one long arrow, and "!=" as one struck out
    // equals sign, and that is what they are read as.
    EXPECT_EQ(on_a_stroke({"→"}, 2), std::string("->"));
    EXPECT_EQ(on_a_stroke({"→"}, 3), std::string("-->"));
    EXPECT_EQ(on_a_stroke({"←"}, 3), std::string("<--"));
    EXPECT_EQ(on_a_stroke({"≠"}, 2), std::string("!="));
    EXPECT_EQ(on_a_stroke({"≠"}, 3), std::string("!=="));
    EXPECT_EQ(on_a_stroke({"="}, 3), std::string("==="));
    // Read as more than there is.
    EXPECT_EQ(on_a_stroke({"=", "≡"}, 3), std::string("==="));
    // An arrow in one cell is an arrow.
    EXPECT_EQ(on_a_stroke({"→"}, 1), std::string("→"));
}

// A line in a proportional font: `drawn` is what is there, and `read` what was
// read, letter for letter, '^' for one that was not. Letters are solid boxes 2
// apart, about as wide as in such a font. The capitals are on rows 10 to 30,
// and b, d, h, k and l stand 2 higher. '!' is one on its head.
Typed set_in(const std::string& read, const std::string& drawn) {
    std::vector<Dab> dabs;
    std::vector<Letter> letters;
    int x = 4;
    for (size_t i = 0; i < drawn.size(); i++) {
        auto in = [&](const char* set) { return std::string(set).find(drawn[i]) != std::string::npos; };
        const int width = in("mwMW") ? 20 : in("Iil1.,'!") ? 3 : in("/ft") ? 8 : in(" ") ? 9 : 13;
        const int top = in("acegmnopqrsuvwxyz!") ? 15 : in("bdhkl") ? 8 : in(".,") ? 27 : in("_") ? 32 : 10;
        const int bottom = in("gpqy,!") ? 35 : in("'") ? 17 : in("_") ? 34 : 30;
        if (drawn[i] != ' ') dabs.push_back({x, top, x + width, bottom, 255});
        if (read[i] != '^') letters.push_back({std::string(1, read[i]), 1, static_cast<float>(x) + static_cast<float>(width) / 2});
        // (Underscores side by side run into one.)
        x += width + (drawn.substr(i, 2) == "__" ? 0 : 2);
    }
    Typed line{ink_with(x + 4, 42, dabs), letters};
    line.ink.top = 8;
    line.ink.bottom = 35;
    return line;
}

std::string set_in_as_text(const std::string& read, const std::string& drawn) {
    Typed line = set_in(read, drawn);
    return proofread_as_text(line.letters, line.ink);
}

TEST(letters_and_ink_are_paired_in_order_however_far_off_a_letter_was_put) {
    // The first few are each put nearer to the next one's ink.
    Typed line = set_in("libS/share", "libs/share");
    for (size_t i = 0; i < 5; i++) line.letters[i].middle += 8;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("libs/share"));
}

TEST(ink_as_tall_as_a_letter_was_hardly_passed_over) {
    // "pull/46" as it was read off a screen: the second l is put on the slash,
    // and the slash where it touches the 4.
    Ink ink = ink_with(80, 36, {{6, 12, 18, 31, 255}, {21, 12, 32, 26, 255}, {35, 7, 38, 26, 255}, {41, 7, 43, 26, 255}, {45, 7, 52, 26, 255}, {53, 8, 66, 26, 255}, {68, 8, 80, 26, 255}});
    ink.top = 7;
    ink.bottom = 31;
    EXPECT_EQ(proofread_as_text({{"p", 1, 13.5f}, {"u", 1, 26.3f}, {"l", 1, 32.7f}, {"l", 1, 48.6f}, {"/", 1, 58.2f}, {"4", 1, 64.5f}, {"6", 1, 77.3f}}, ink), std::string("pull/46"));
    // Between an l and a dot, what was read is the l.
    Typed line = set_in("bal^bd", "bal.bd");
    line.letters[2].middle += 3;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("bal.bd"));
}

TEST(a_letter_in_two_parts_is_one) {
    // A "u" whose thin middle is too faint to be ink.
    Typed line = set_in("sun", "sun");
    draw(line.ink, {{25, 15, 26, 30, 100}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("sun"));
}

TEST(in_a_proportional_line_a_letter_is_a_capital_if_the_recogniser_thought_of_one) {
    Typed line = set_in("Dear sir", "Dear Sir");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("Dear sir"));
    line.letters[5].other = "S";
    line.letters[5].other_confidence = 0.01f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("Dear Sir"));
}

TEST(in_a_proportional_line_an_l_stands_higher_than_an_I) {
    EXPECT_EQ(set_in_as_text("WIrLayershell", "WlrLayershell"), std::string("WlrLayershell"));
    EXPECT_EQ(set_in_as_text("RapidAl", "RapidAI"), std::string("RapidAI"));
}

TEST(in_a_proportional_line_an_l_may_have_a_tail_that_an_I_has_not) {
    // Both as tall, and the second with a foot to the right of its stem.
    auto tailed = [](const std::string& read) {
        Typed line = set_in(read, "HmnaII");
        draw(line.ink, {{79, 28, 82, 30, 255}});
        return line;
    };
    Typed line = tailed("HmnaII");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("HmnaIl"));
    // One with no tail beside it is an I, if the recogniser thought of that.
    line = tailed("Hmnall");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("Hmnall"));
    line.letters[4].other = "I";
    line.letters[4].other_confidence = 0.01f;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("HmnaIl"));
    // Two that touch are not one letter with a tail.
    line = set_in("HmnaTI", "HmnaTI");
    draw(line.ink, {{84, 10, 92, 12, 255}, {85, 28, 92, 30, 255}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("HmnaTI"));
}

TEST(ink_beside_a_mark_that_was_put_elsewhere_is_that_marks) {
    // "tps://docs", as it was read off a screen: the second slash is where the
    // "d" is.
    Ink ink = ink_with(96, 36, {{7, 12, 12, 24, 255}, {13, 14, 22, 28, 255}, {24, 14, 31, 24, 255}, {34, 15, 36, 24, 255}, {38, 11, 43, 26, 255}, {45, 10, 50, 26, 255}, {53, 11, 61, 24, 255}, {63, 14, 72, 24, 255}, {74, 14, 82, 24, 255}, {84, 14, 91, 24, 255}});
    ink.top = 10;
    ink.bottom = 28;
    EXPECT_EQ(proofread_as_text({{"t", 1, 11.6f}, {"p", 1, 17.6f}, {"s", 1, 23.6f}, {":", 1, 29.7f}, {"/", 1, 38.7f}, {"/", 1, 53.8f}, {"d", 1, 59.8f}, {"o", 1, 65.8f}, {"c", 1, 77.9f}, {"s", 1, 83.9f}}, ink), std::string("tps://docs"));
}

TEST(letters_that_share_ink_are_as_wide_as_it_is) {
    // The dot was put where the "c" is, which is no wider than a letter.
    Typed line = set_in("shell.cpp", "shell.cpp");
    line.letters[5].middle += 16;
    line.letters[6].middle += 9;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("shell.cpp"));
}

TEST(a_mark_that_was_not_read_is_put_back) {
    EXPECT_EQ(set_in_as_text("^./src", "../src"), std::string("../src"));
    EXPECT_EQ(set_in_as_text("main^rs", "main.rs"), std::string("main.rs"));
    EXPECT_EQ(set_in_as_text("a^b", "a_b"), std::string("a_b"));
    EXPECT_EQ(set_in_as_text("^Hola", "!Hola"), std::string("¡Hola"));
}

TEST(an_l_is_never_a_dot) {
    EXPECT_EQ(set_in_as_text("balbd", "ba.bd"), std::string("balbd"));
}

TEST(a_bit_of_a_thin_slash_is_no_dot) {
    // The slash of "ab/cd" in two bits, and fainter between them.
    Typed line = set_in("ab/cd", "ab/cd");
    draw(line.ink, {{34, 10, 42, 30, 0}, {39, 10, 42, 24, 255}, {36, 24, 40, 27, 100}, {34, 27, 37, 30, 255}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("ab/cd"));
}

TEST(two_letters_of_a_kind_read_as_one_are_two) {
    EXPECT_EQ(set_in_as_text("Wil^iam", "William"), std::string("William"));
    // But two strokes are one double quote, and the halves of a W one W.
    EXPECT_EQ(set_in_as_text("\"^ab", "''ab"), std::string("\"ab"));
    Typed line = set_in("Wide", "Wide");
    draw(line.ink, {{13, 10, 15, 30, 0}});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("Wide"));
}

TEST(a_stroke_under_a_proportional_line_is_as_many_underscores_as_it_is_long) {
    EXPECT_EQ(set_in_as_text("_^init", "__init"), std::string("__init"));
    EXPECT_EQ(set_in_as_text("bl_config", "bl_config"), std::string("bl_config"));
}

TEST(an_underscore_lost_in_an_underline_is_found) {
    // It lies on the line under the text, and only its width and a notion of
    // the recogniser's tell it from a space.
    auto underlined = [](const std::string& drawn) {
        Typed line = set_in("bl config", drawn);
        draw(line.ink, {{0, 32, line.ink.width, 34, 64}});
        line.ink.rules.push_back({0, 32, line.ink.width, 34});
        line.letters[2].other = "_";
        line.letters[2].other_confidence = 0.04f;
        return line;
    };
    Typed line = underlined("bl_config");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("bl_config"));
    line = underlined("bl config");
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("bl config"));
    // It is between letters.
    line = underlined("bl_config");
    line.letters[1].text = ")";
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("b) config"));
    line = underlined("bl config");
    // And a ">" over a line looks like a "≥".
    line.letters[0].text = "b";
    line.letters[1].text = "≥";
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("b> config"));
}

TEST(in_a_proportional_line_a_space_that_was_passed_over_is_put_back_beside_a_mark) {
    EXPECT_EQ(set_in_as_text("Two,^words", "Two, words"), std::string("Two, words"));
    // Between letters only what is far apart, as a label is from its title: in
    // small type a letter may be paired with the ink beside its own.
    EXPECT_EQ(set_in_as_text("Two^words", "Two words"), std::string("Twowords"));
    EXPECT_EQ(set_in_as_text("Two^^words", "Two  words"), std::string("Two words"));
    // And there is none in "://".
    EXPECT_EQ(set_in_as_text("ws:^//a", "ws, //a"), std::string("ws://a"));
}

TEST(in_a_proportional_line_a_space_that_was_read_is_one) {
    Typed line = set_in("words", "words");
    line.letters.insert(line.letters.begin() + 2, {" ", 1, 38});
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("wo rds"));
}

TEST(a_label_is_measured_by_its_own_letters) {
    // "Bad macOS", the label in smaller ones and on a ground of its own.
    Ink ink = ink_with(130, 42, {{4, 10, 17, 30, 255}, {19, 15, 32, 30, 255}, {34, 8, 47, 30, 255}, {70, 21, 82, 30, 255}, {84, 21, 91, 30, 255},
        {93, 21, 100, 30, 255}, {102, 18, 112, 30, 255}, {114, 18, 122, 30, 255}});
    ink.top = 8;
    ink.bottom = 30;
    ink.seams = {62, 126};
    const std::vector<Letter> letters = {{"B", 1, 10}, {"a", 1, 25}, {"d", 1, 40}, {" ", 1, 58}, {"m", 1, 76}, {"a", 1, 87}, {"c", 1, 96}, {"O", 1, 107}, {"S", 1, 118}};
    EXPECT_EQ(proofread_as_text(letters, ink), std::string("Bad macOS"));
}

TEST(a_line_with_no_legible_ink_stays_as_read) {
    Typed line = typed("abs0", "sTTO");
    line.ink.legible = false;
    EXPECT_EQ(proofread_as_text(line.letters, line.ink), std::string("abs0"));
}

// ---- Queue

TEST(a_fast_core_takes_the_costliest_piece_and_a_slow_one_the_cheapest) {
    Queue queue({50, 100, 10, 80, 20}, 2);
    EXPECT_EQ(queue.take(true), 1);
    EXPECT_EQ(queue.take(false), 2);
    EXPECT_EQ(queue.take(true), 3);
}

TEST(a_slow_core_stops_when_the_fast_ones_would_be_done_first) {
    // A slow core takes three times as long. With 100 taken, 160 is left for
    // two fast cores, 80 each: the 10 would take a slow core 30, so it takes
    // it. Then 150 is left, 75 each: the 20 would take it 60. Then 130, 65
    // each: the 50 would take it 150, so the fast cores are left to it.
    Queue queue({100, 80, 50, 20, 10}, 2);
    EXPECT_EQ(queue.take(true), 0);
    EXPECT_EQ(queue.take(false), 4);
    EXPECT_EQ(queue.take(false), 3);
    EXPECT_EQ(queue.take(false), -1);
    EXPECT_EQ(queue.take(true), 1);
    EXPECT_EQ(queue.take(true), 2);
    EXPECT_EQ(queue.take(true), -1);
}

TEST(every_piece_is_taken_once) {
    Queue queue({5, 5, 5}, 1);
    int taken[3] = {0, 0, 0};
    for (int i; (i = queue.take(true)) >= 0;) taken[i]++;
    EXPECT_EQ(taken[0], 1);
    EXPECT_EQ(taken[1], 1);
    EXPECT_EQ(taken[2], 1);
}

TEST(a_queue_is_empty_once_every_piece_is_taken_not_once_a_slow_core_is_refused) {
    Queue queue({100, 90}, 1);
    EXPECT_EQ(queue.empty(), false);
    EXPECT_EQ(queue.take(false), -1);
    EXPECT_EQ(queue.empty(), false);
    queue.take(true);
    queue.take(true);
    EXPECT_EQ(queue.empty(), true);
}

TEST(with_no_fast_cores_every_core_is_one) {
    // A machine whose cores are all alike says so with none marked fast.
    Queue queue({100, 10}, 0);
    EXPECT_EQ(queue.take(false), 0);
    EXPECT_EQ(queue.take(false), 1);
    EXPECT_EQ(queue.take(false), -1);
}

// ---- text_boxes

// A map of `width` × `height` with rectangles of one probability each.
struct Blob {
    int x1, y1, x2, y2;
    float p;
};

std::vector<float> map_of(int width, int height, std::vector<Blob> blobs) {
    std::vector<float> map(static_cast<size_t>(width) * height, 0.0f);
    for (const Blob& b : blobs)
        for (int y = b.y1; y < b.y2; y++)
            for (int x = b.x1; x < b.x2; x++) map[static_cast<size_t>(y) * width + x] = b.p;
    return map;
}

TEST(a_blob_is_a_box_grown_by_its_area_over_its_perimeter) {
    auto map = map_of(64, 32, {{10, 8, 30, 16, 0.9f}});
    auto boxes = text_boxes(map.data(), 64, 32);
    EXPECT_EQ(boxes.size(), 1u);
    if (boxes.size() != 1) return;
    // 20 × 8: 160 × 1.6 / (2 × 28) = 4.571 on every side
    EXPECT_NEAR(boxes[0].x1, 10 - 4.571, 0.01);
    EXPECT_NEAR(boxes[0].y1, 8 - 4.571, 0.01);
    EXPECT_NEAR(boxes[0].x2, 30 + 4.571, 0.01);
    EXPECT_NEAR(boxes[0].y2, 16 + 4.571, 0.01);
    EXPECT_NEAR(boxes[0].score, 0.9, 1e-5);
}

TEST(a_box_stays_inside_the_map) {
    auto map = map_of(64, 32, {{0, 0, 20, 8, 0.9f}, {50, 26, 64, 32, 0.9f}});
    auto boxes = text_boxes(map.data(), 64, 32);
    EXPECT_EQ(boxes.size(), 2u);
    for (const Box& b : boxes) {
        EXPECT_EQ(b.x1 >= 0 && b.y1 >= 0 && b.x2 <= 64 && b.y2 <= 32, true);
    }
}

TEST(a_faint_blob_is_no_box) {
    // Text by the pixel (over 0.3), but not on average (under 0.5).
    auto map = map_of(64, 32, {{10, 8, 30, 16, 0.4f}});
    EXPECT_EQ(text_boxes(map.data(), 64, 32).size(), 0u);
}

TEST(a_speck_is_no_box) {
    auto map = map_of(64, 32, {{10, 8, 30, 10, 0.9f}, {40, 8, 42, 20, 0.9f}});
    EXPECT_EQ(text_boxes(map.data(), 64, 32).size(), 0u);
}

TEST(blobs_apart_are_boxes_apart_and_blobs_touching_are_one) {
    // Two a pixel apart, and two that meet at a corner.
    auto apart = map_of(64, 32, {{4, 4, 14, 10, 0.9f}, {15, 4, 25, 10, 0.9f}});
    EXPECT_EQ(text_boxes(apart.data(), 64, 32).size(), 2u);
    auto corner = map_of(64, 32, {{4, 4, 14, 10, 0.9f}, {14, 10, 24, 16, 0.9f}});
    auto boxes = text_boxes(corner.data(), 64, 32);
    EXPECT_EQ(boxes.size(), 1u);
}

TEST(an_l_shaped_blob_is_scored_over_its_own_pixels) {
    // A full row and a full column of 0.9: its bounding box is mostly empty,
    // but the blob itself is sure.
    auto map = map_of(64, 48, {{4, 4, 44, 9, 0.9f}, {4, 9, 9, 44, 0.9f}});
    auto boxes = text_boxes(map.data(), 64, 48);
    EXPECT_EQ(boxes.size(), 1u);
    if (boxes.size() == 1) EXPECT_NEAR(boxes[0].score, 0.9, 1e-5);
}

// ---- join_boxes

std::string boxes_as_text(const std::vector<Box>& boxes) {
    std::ostringstream out;
    for (const Box& b : boxes) out << b.x1 << "," << b.y1 << "-" << b.x2 << "," << b.y2 << " ";
    return out.str();
}

TEST(boxes_that_nearly_touch_on_a_row_are_one) {
    // 20 tall and 6 apart: one line, read in two. (Each box is grown sideways
    // by 0.35 of its height.)
    EXPECT_EQ(boxes_as_text(join_boxes({{10, 10, 60, 30, 0.9f}, {66, 11, 120, 31, 0.8f}})), std::string("2.65,10-127.35,31 "));
    // Three in a row, given out of order.
    EXPECT_EQ(boxes_as_text(join_boxes({{130, 10, 160, 30, 0.9f}, {10, 10, 60, 30, 0.9f}, {64, 10, 126, 30, 0.9f}})), std::string("3,10-167,30 "));
}

TEST(a_box_is_grown_for_the_marks_at_its_ends_but_no_further_than_half_way_to_the_next) {
    EXPECT_EQ(boxes_as_text(join_boxes({{10, 10, 60, 30, 0.9f}, {72, 10, 120, 30, 0.9f}})), std::string("3,10-66,30 66,10-127,30 "));
}

TEST(boxes_apart_or_on_other_rows_stay_as_they_are) {
    // More than half their height apart.
    EXPECT_EQ(join_boxes({{10, 10, 60, 30, 0.9f}, {75, 10, 120, 30, 0.9f}}).size(), 2u);
    // One above the other.
    EXPECT_EQ(join_boxes({{10, 10, 60, 30, 0.9f}, {10, 32, 60, 52, 0.9f}}).size(), 2u);
    // A small box beside a tall one: not one line.
    EXPECT_EQ(join_boxes({{10, 10, 60, 30, 0.9f}, {62, 10, 120, 70, 0.9f}}).size(), 2u);
}

// ---- read_glyphs

TEST(glyphs_are_the_likeliest_class_of_each_run) {
    // Classes: 0 blank, 1 "a", 2 "b". Steps: a a _ a b b.
    const float output[] = {
        0.1f, 0.8f, 0.1f,
        0.2f, 0.7f, 0.1f,
        0.9f, 0.05f, 0.05f,
        0.3f, 0.6f, 0.1f,
        0.1f, 0.1f, 0.8f,
        0.05f, 0.0f, 0.95f,
    };
    auto glyphs = read_glyphs(output, 6, 3);
    EXPECT_EQ(glyphs.size(), 3u);
    if (glyphs.size() != 3) return;
    EXPECT_EQ(glyphs[0].index, 1);
    EXPECT_EQ(glyphs[0].first, 0);
    EXPECT_EQ(glyphs[0].last, 1);
    EXPECT_NEAR(glyphs[0].confidence, 0.8, 1e-6);
    // The same letter again, past a blank, is a second one.
    EXPECT_EQ(glyphs[1].index, 1);
    EXPECT_EQ(glyphs[1].first, 3);
    EXPECT_EQ(glyphs[1].last, 3);
    EXPECT_NEAR(glyphs[1].confidence, 0.6, 1e-6);
    EXPECT_EQ(glyphs[2].index, 2);
    EXPECT_EQ(glyphs[2].first, 4);
    EXPECT_EQ(glyphs[2].last, 5);
    EXPECT_NEAR(glyphs[2].confidence, 0.95, 1e-6);
}

TEST(a_glyph_comes_with_what_it_would_have_been_otherwise) {
    // Classes: 0 blank, 1 "a", 2 "b", 3 "c". Where it is surest of the a, c is
    // next, however likely b is on the step before; the blank does not count.
    const float output[] = {0.1f, 0.5f, 0.4f, 0.0f, 0.15f, 0.7f, 0.05f, 0.1f};
    auto glyphs = read_glyphs(output, 2, 4);
    EXPECT_EQ(glyphs.size(), 1u);
    if (glyphs.size() != 1) return;
    EXPECT_EQ(glyphs[0].other, 3);
    EXPECT_NEAR(glyphs[0].other_confidence, 0.1, 1e-6);
}

TEST(glyphs_of_nothing_but_blanks_are_none) {
    const float output[] = {0.9f, 0.1f, 0.8f, 0.2f};
    EXPECT_EQ(read_glyphs(output, 2, 2).size(), 0u);
    EXPECT_EQ(read_glyphs(output, 0, 2).size(), 0u);
}

TEST(two_letters_side_by_side_without_a_blank_are_two) {
    // a b: no blank between different classes.
    const float output[] = {0.1f, 0.8f, 0.1f, 0.1f, 0.2f, 0.7f};
    auto glyphs = read_glyphs(output, 2, 3);
    EXPECT_EQ(glyphs.size(), 2u);
    if (glyphs.size() == 2) {
        EXPECT_EQ(glyphs[0].index, 1);
        EXPECT_EQ(glyphs[1].index, 2);
        EXPECT_EQ(glyphs[1].first, 1);
    }
}

// ---- rows_of

std::string rows_as_text(const std::vector<std::vector<int>>& rows) {
    std::string text;
    for (const auto& row : rows) {
        for (int i : row) text += std::to_string(i) + " ";
        text += "| ";
    }
    return text;
}

TEST(rows_run_top_to_bottom_and_left_to_right) {
    // Given out of order: 0 below, 1 top right, 2 top left.
    std::vector<Box> boxes = {{0, 20, 10, 30, 1}, {20, 2, 30, 12, 1}, {0, 0, 10, 10, 1}};
    EXPECT_EQ(rows_as_text(rows_of(boxes)), std::string("2 1 | 0 | "));
}

TEST(a_tall_box_beside_two_lines_is_a_row_of_its_own) {
    // 0 and 1 are two lines; 2 spans both, so it belongs with neither, and
    // does not make one row of them.
    std::vector<Box> boxes = {{0, 0, 10, 10, 1}, {0, 12, 10, 22, 1}, {20, 0, 30, 22, 1}};
    auto rows = rows_of(boxes);
    EXPECT_EQ(rows.size(), 3u);
}

TEST(rows_of_nothing_are_none) { EXPECT_EQ(rows_of({}).size(), 0u); }

// ---- to_json

TEST(json_is_lines_of_words) {
    std::vector<std::vector<Word>> lines = {{{"git", 1, 2, 3, 4}, {"clone", 10.5f, 2, 30.25f, 4}}, {{"x", 0, 0, 1, 1}}};
    EXPECT_EQ(to_json(lines),
        std::string(R"([[{"text":"git","x":1,"y":2,"w":3,"h":4},{"text":"clone","x":10.5,"y":2,"w":30.25,"h":4}],)"
                    R"([{"text":"x","x":0,"y":0,"w":1,"h":1}]])"));
}

TEST(json_of_no_lines_is_an_empty_list) { EXPECT_EQ(to_json({}), std::string("[]")); }

TEST(json_escapes_what_a_string_cannot_hold) {
    std::vector<std::vector<Word>> lines = {{{"a\"b\\c\td\x01", 0, 0, 1, 1}}};
    EXPECT_EQ(to_json(lines), std::string(R"([[{"text":"a\"b\\c\td\u0001","x":0,"y":0,"w":1,"h":1}]])"));
}

TEST(json_keeps_text_that_is_not_ascii) {
    std::vector<std::vector<Word>> lines = {{{"caf\xc3\xa9", 0, 0, 1, 1}}};
    EXPECT_EQ(to_json(lines), std::string("[[{\"text\":\"caf\xc3\xa9\",\"x\":0,\"y\":0,\"w\":1,\"h\":1}]]"));
}

}  // namespace

int main(int argc, char** argv) {
    std::string only = argc > 1 ? argv[1] : "";
    int ran = 0;
    for (const Test& test : tests()) {
        if (!only.empty() && std::string(test.name).find(only) == std::string::npos) continue;
        int before = failures;
        try {
            test.run();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "  threw: %s\n", e.what());
            failures++;
        }
        std::fprintf(stderr, "%s %s\n", failures == before ? "ok  " : "FAIL", test.name);
        ran++;
    }
    std::fprintf(stderr, "%d tests, %d failed checks\n", ran, failures);
    return failures == 0 ? 0 : 1;
}
