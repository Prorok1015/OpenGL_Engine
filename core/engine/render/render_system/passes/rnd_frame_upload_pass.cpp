#include "rnd_frame_upload_pass.h"
#include <snk/render/rnd_bindings.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/common/eng_profiler.h>
#include <snk/common/mem_allocator.h>
#include "rnd_gpu_profiler.h"

namespace {
// The shaders read sampler 0 at the rect of the object block alone.
glm::vec4 sampler0_uv_rect(const rnd::per_draw_params *own, const rnd::render_context &context, rnd::material_instance_id id) {
  if (own && (own->texture.is_valid() || own->uv_rect != rnd::whole_uv_rect)) {
    return own->uv_rect;
  }
  if (!id.is_valid()) {
    return rnd::whole_uv_rect;
  }
  const auto &rects = context.material(id).runtime.sampler_uv_rects;
  return rects.empty() ? rnd::whole_uv_rect : rects.front();
}

rnd::object_data object_of(const rnd::render_context &context, const rnd::render_packet_t &packet, const rnd::draw_call_t &dc, bool linear) {
  rnd::object_data object;
  object.world = dc.transform;
  object.bone_offset = packet.bone_base + dc.bone_offset;
  if (const rnd::object_params *params = packet.params_of(dc)) {
    object.param_mask = params->mask;
    for (std::uint32_t i = 0; i < rnd::object_param_vectors; ++i) {
      object.params[i] = params->values[i];
    }
    if (linear && params->mask != 0 && dc.material.is_valid()) {
      const rnd::compiled_material &material = context.material(dc.material);
      if (material.knows_colors) {
        rnd::decode_object_colors(*material.params_block, params->mask, object.params);
      }
    }
  }
  const rnd::per_draw_params *own = packet.per_draw_of(dc);
  object.uv_rect = sampler0_uv_rect(own, context, dc.material);
  if (own) {
    object.tint = own->tint;
    object.slice = own->slice;
    object.slice_uv = own->slice_uv;
  }
  return object;
}
} // namespace

namespace rnd {
void frame_upload_pass::execute(render_context &context,
                                driver::driver_interface & /*drv*/) {
  PROFILE_SCOPE("Pass.FrameUpload");
  PROFILE_GPU_SCOPE("Pass.FrameUpload");
  const auto packets = context.packets();
  if (packets.empty()) {
    return;
  }

  std::size_t object_count = 0;
  std::size_t bone_count = 0;
  const auto draws_of = [](const rnd::render_packet_t &packet) {
    return packet.opaque_draws.size() + packet.transparent_draws.size() + packet.shadow_draws.size();
  };
  const auto shown_twice = [this](const rnd::render_packet_t &packet) {
    return m_added_passes && packet.linear_color && rnd::is_window_view(packet);
  };
  for (const auto &packet : packets) {
    object_count += draws_of(packet) * (shown_twice(packet) ? 2 : 1);
    bone_count += packet.bones.matrices.size();
  }

  std::pmr::vector<rnd::object_data> objects(ds::frame_allocator());
  objects.reserve(object_count);
  std::pmr::vector<glm::mat4> bones(ds::frame_allocator());
  bones.reserve(bone_count);

  // Every geometry of the frame is asked for, drawn or not: a mesh left out of this view (#2047) is loaded when it first
  // appears and is not let go of as one nothing draws, so turning the camera costs no upload.
  for (const auto &packet : packets) {
    for (const res::tag &geometry : packet.geometries) {
      if (geometry.is_valid()) context.geometry(geometry);
    }
  }

  for (auto &packet : packets) {
    packet.object_base = static_cast<uint32_t>(objects.size());
    packet.bone_base = static_cast<uint32_t>(bones.size());
    bones.insert(bones.end(), packet.bones.matrices.begin(),
                 packet.bones.matrices.end());

    const auto push_draws = [&](bool linear) {
      for (const auto *draws : {&packet.opaque_draws, &packet.transparent_draws, &packet.shadow_draws}) {
        for (const auto &dc : *draws) {
          objects.push_back(object_of(context, packet, dc, linear));
        }
      }
    };
    push_draws(packet.linear_color);
    if (shown_twice(packet)) {
      packet.display_object_base = static_cast<uint32_t>(objects.size());
      push_draws(false);
    }
  }

  context.upload_objects(objects, bones);
}
} // namespace rnd
