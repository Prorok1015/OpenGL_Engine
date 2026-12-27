#pragma once
#include <snk/common/snk_api.h>
#include <snk/render/rnd_render_pass_interface.h>

namespace rnd {
// Runs before every pass that draws: puts the per-draw data of all packets (ObjectData, bone matrices) on
// the GPU in one upload each, so a draw only binds its element.
class SNK_API frame_upload_pass : public render_pass_interface {
public:
  virtual void execute(render_context &context,
                       driver::driver_interface &drv) override;
  // The ring of per-draw data covers the packets of every group.
  virtual bool once_per_frame() const override { return true; }
  // Whether a pass is added over the pictures of the window's views.
  void set_added_passes(bool added) { m_added_passes = added; }

private:
  bool m_added_passes = false;
};
} // namespace rnd
