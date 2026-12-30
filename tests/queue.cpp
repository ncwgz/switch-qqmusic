#include "play_queue.hpp"
#include <cassert>
#include <iostream>
#include <set>

int main() {
    using namespace qqm;
    PlayQueue q(123);
    q.previous();
    q.advance(true);
    assert(!q.select({}, 0));
    std::vector<Song> results(40);
    for (size_t i = 0; i < results.size(); ++i) results[i].mid = std::to_string(i);
    assert(!q.select(results, 40));
    assert(q.select(results, 23));
    results[23].mid = "changed";
    results.clear();
    assert(q.size() == 40 && q.mode() == PlayMode::List);
    assert(q.current().mid == "23");
    for (size_t i = 1; i <= 40; ++i) {
        q.advance(true);
        assert(q.current().mid == std::to_string((23+i)%40));
    }
    q.previous();
    assert(q.current().mid == "22");
    q.cycleMode();
    assert(q.mode() == PlayMode::Shuffle && q.current().mid == "22");
    for (int pass = 0; pass < 4; ++pass) {
        std::set<std::string> seen;
        for (size_t i = 0; i < q.size(); ++i) {
            auto mid = q.current().mid;
            assert(seen.insert(mid).second);
            q.advance(true);
            assert(q.current().mid != mid);
        }
    }
    auto mid = q.current().mid;
    q.cycleMode();
    assert(q.mode() == PlayMode::Single);
    q.advance(true);
    assert(q.current().mid == mid);
    q.advance();
    assert(q.current().mid != mid);
    q.previous();
    q.cycleMode();
    assert(q.mode() == PlayMode::List && q.current().mid == mid);
    assert(q.select({Song{}}, 0));
    for (int i = 0; i < 3; ++i) {
        q.advance(true);
        q.previous();
        q.cycleMode();
        assert(q.position() == 0);
    }
    std::vector<Song> batch(2);
    batch[0].mid = "a";
    batch[1].mid = "b";
    assert(q.select(batch, 0, true) && q.mode() == PlayMode::Radio && !q.needsBatch());
    assert(q.contains("b") && !q.contains("c"));
    q.advance(true);
    assert(q.needsBatch() && q.current().mid == "b");
    q.cycleMode();
    assert(q.mode() == PlayMode::List && !q.needsBatch());
    q.advance(true);
    assert(q.current().mid == "a");
    q.cycleMode();
    assert(q.mode() == PlayMode::Shuffle && !q.needsBatch());
    q.cycleMode();
    q.advance(true);
    assert(q.mode() == PlayMode::Single && q.current().mid == "a");
    q.cycleMode();
    assert(q.mode() == PlayMode::Radio);
    assert(q.select({batch[1]}, 0, true) && q.needsBatch());
    assert(q.select(batch, 0) && !q.fromForYou() && q.mode() == PlayMode::List);
    std::cout << "PASS: For You batch boundaries and mode switching\n";
    std::cout << "PASS: 40-result snapshot, selected start, wrap, shuffle rounds, repeat one, manual controls, empty and single queues\n";
}
