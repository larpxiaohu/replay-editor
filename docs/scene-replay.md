# Scene replay session

Construct one replay::scene::SceneReplay per editor session on the host owner thread. The host must outlive the session and serialize all operations, including destruction. The interface is in include/replay/scene_replay.hpp.

Call enter with the verified offline session epoch. Admission returns ready or picture. The host grants a unique lease only after synchronizing live writers, save admission, and the renderer. Each seek or play takes a decoded entity frame, clip-relative microseconds and a synchronous camera evaluator for that same sample. Seek on timeline jumps, authored camera cuts, resize and projection changes. Play reuses clones and accepted view history for continuous frames. Seek rebuilds clones and resets history even at the same timestamp.

The host stages isolated poses under the pending main-view tag. Retiring a pose scene must invalidate its publication and enqueue safe disposal. publish revalidates the lease, tags and local session and commits the hidden pose and view together before culling. A rejected publish must leave no partially visible sample. end transfers cleanup to the host, which restores native camera history and releases its simulation and save gate after GPU retirement. Host teardown must also handle abrupt mod unload.

Failure latches picture mode until enter. show_recorded_picture samples the recorded clip at the requested time and reports whether a picture was available. The caller receives scene, picture, unavailable or inactive. An export requiring an authored viewpoint must accept only scene. exit is idempotent.

The owner-thread adapter, real pre-culling hook, fence handling and picture presentation are host integration points. The standalone C++17 test tests/scene_replay_test.cpp exercises their ordering with a fake host. Build with the repository include directory and assertions enabled.
