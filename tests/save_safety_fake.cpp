#include <cassert>
#include <initializer_list>
#ifdef NDEBUG
#error This contract test requires assertions
#endif

enum class Trigger { manual, autosave, checkpoint, script, exit_save, maintenance, erase };

struct FakeHost {
    unsigned lease = 0, serial = 0, generation = 1;
    unsigned pending = 0, mutations = 0;
    int world = 17, saved = 17;

    unsigned freeze(bool verified_offline) {
        if (!verified_offline || pending || lease) return 0;
        lease = ++serial;
        ++generation;
        world = 99; // Distinguishable replay pose.
        return lease;
    }

    bool begin(Trigger, unsigned job_generation) {
        if (lease || job_generation != generation) return false;
        ++pending;
        return true;
    }

    void finish(Trigger t) {
        assert(pending && !lease);
        if (t == Trigger::erase) saved = -1;
        else if (t != Trigger::maintenance) saved = world;
        ++mutations; // Even a read may perform housekeeping.
        --pending;
    }

    bool restore(unsigned token, bool clean) {
        if (!token || token != lease || !clean) return false;
        world = 17;
        ++generation;
        lease = 0;
        return true;
    }
};

int main() {
    for (auto trigger : {Trigger::manual, Trigger::autosave, Trigger::checkpoint,
                         Trigger::script, Trigger::exit_save, Trigger::maintenance,
                         Trigger::erase}) {
        FakeHost h;
        assert(!h.freeze(false));
        assert(h.begin(trigger, h.generation));
        assert(!h.freeze(true));
        h.finish(trigger);
        int baseline = h.saved;
        unsigned first = h.freeze(true);
        assert(first);
        unsigned replay_job = h.generation;
        assert(!h.begin(trigger, replay_job));
        assert(!h.restore(first, false)); // Failed cleanup / unload.
        assert(!h.begin(Trigger::exit_save, h.generation));
        assert(h.saved == baseline && h.mutations == 1);
        assert(h.restore(first, true));
        assert(!h.begin(trigger, replay_job));
        unsigned second = h.freeze(true);
        assert(second && !h.restore(first, true));
        assert(!h.begin(trigger, h.generation));
        assert(h.restore(second, true));
        assert(h.begin(Trigger::manual, h.generation));
        h.finish(Trigger::manual);
        assert(h.saved == 17 && h.mutations == 2);
    }
}
