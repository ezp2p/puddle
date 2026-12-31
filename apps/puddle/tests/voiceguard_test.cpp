/* What a listener in a Pool's voice room takes: each frame once, under the room's key (federation/voiceguard.h). */
#include "federation/voiceguard.h"

#include <cstdio>

using puddle::pool::Key;
using puddle::voice::Guard;

static int failed;
#define CHECK(x)                                                   \
    do {                                                           \
        if (!(x))                                                  \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x), failed++; \
    } while (0)

static std::string sealed(const Key &k, const std::string &context, unsigned char salt_byte, uint32_t counter, char kind = 'a')
{
    unsigned char salt[puddle::pool::VOICE_SALT_LEN] = { salt_byte };
    const unsigned char data[] = "ribbit";
    return puddle::pool::voice_seal(k, context, salt, counter, kind, data, sizeof data);
}

static bool plays(Guard &g, const std::string &context, const std::string &frame, int64_t now = 0, char kind = 'a')
{
    std::string plain;
    return g.open("pool", context, kind, (const unsigned char *)frame.data(), frame.size(), now, &plain);
}

int main()
{
    Key first, second, third;
    first.fill(1), second.fill(2), third.fill(3);
    const std::string frog = puddle::pool::voice_context("pool", "channel", "frog");
    const std::string toad = puddle::pool::voice_context("pool", "channel", "toad");
    Guard g;
    CHECK(!plays(g, frog, sealed(first, frog, 1, 0))); /* in no room */
    g.enter("pool", &first);

    /* once each, late ones too */
    CHECK(plays(g, frog, sealed(first, frog, 1, 0)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 0)));
    CHECK(plays(g, frog, sealed(first, frog, 1, 5)));
    CHECK(plays(g, frog, sealed(first, frog, 1, 3)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 3)));
    /* each kind of media apart, and each sender */
    CHECK(plays(g, frog, sealed(first, frog, 1, 3, 'c'), 0, 'c'));
    CHECK(plays(g, toad, sealed(first, toad, 1, 3)));
    CHECK(!plays(g, toad, sealed(first, frog, 1, 9))); /* not theirs */
    /* too far behind */
    CHECK(plays(g, frog, sealed(first, frog, 1, 10000)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 10000 - Guard::WINDOW)));
    CHECK(plays(g, frog, sealed(first, frog, 1, 10001 - Guard::WINDOW)));

    /* a new connection of theirs: the old one can't be played again, nor after we leave and come back */
    CHECK(plays(g, frog, sealed(first, frog, 2, 0)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 10000)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 9999)));
    CHECK(plays(g, frog, sealed(first, frog, 2, 1)));
    g.enter("pool", &first);
    CHECK(!plays(g, frog, sealed(first, frog, 2, 1)));
    CHECK(!plays(g, frog, sealed(first, frog, 1, 5)));

    /* the key changes: the one before for a moment, then not; never one older than that */
    g.key("pool", second, 1000);
    CHECK(plays(g, frog, sealed(second, frog, 3, 0), 1000));
    CHECK(plays(g, toad, sealed(first, toad, 4, 0), 1000 + Guard::OLD_KEY_MS - 1));
    g.key("pool", second, 1000 + Guard::OLD_KEY_MS - 1); /* said again: no more time */
    CHECK(!plays(g, toad, sealed(first, toad, 4, 1), 1000 + Guard::OLD_KEY_MS));
    g.key("pool", third, 40000);
    CHECK(!plays(g, toad, sealed(first, toad, 4, 2), 40000));
    CHECK(plays(g, toad, sealed(second, toad, 4, 3), 40000));
    /* coming in after a change: only the key there is now */
    g.enter("pool", &third);
    CHECK(!plays(g, toad, sealed(second, toad, 4, 4), 40000));
    CHECK(plays(g, toad, sealed(third, toad, 4, 5), 40000));
    g.enter("pool", nullptr);
    CHECK(!plays(g, toad, sealed(third, toad, 4, 6), 40000));

    return failed ? 1 : 0;
}
