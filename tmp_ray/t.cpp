#include "core/engine/scene/scn_spatial_mesh_backend.cpp"
#include <cstdio>
#include <fstream>
#include <iterator>
int main(int, char** argv){
 std::ifstream in(argv[1],std::ios::binary); std::vector<char> d((std::istreambuf_iterator<char>(in)),{});
 alignas(rnd::geometry_desc) static unsigned char raw[sizeof(rnd::geometry_desc)]{}; auto* g=reinterpret_cast<rnd::geometry_desc*>(raw);
 new(&g->vertices) std::remove_reference_t<decltype(g->vertices)>; new(&g->indices) std::remove_reference_t<decltype(g->indices)>;
 g->vertices.resize(68488); std::memcpy(g->vertices.data(),d.data()+16,68488); g->indices.resize(26496/4); std::memcpy(g->indices.data(),d.data()+68512,26496);
 auto tree=std::make_shared<triangle_tree>(); tree->geometry=std::shared_ptr<rnd::geometry_desc>(g,[](auto*){}); tree->stride=56;
 std::vector<ds::bvh<std::uint32_t>::item> items; for(std::uint32_t i=0;i+2<g->indices.size();i+=3){ ds::aabb3 b; for(int k=0;k<3;k++){glm::vec3 p; read_position(*tree,g->indices[i+k],p); ds::expand(b,p);} items.push_back({b,i}); }
 tree->triangles.build(std::move(items)); tree->box=tree->triangles.bounds();
 entry e; e.tree=tree; e.set_world(glm::mat4{1.f});
 scn::ray_filter f; volatile float one=1.f; 
 for(auto p:{glm::vec2{0,0},{0.3f,0.3f},{-0.45f,0.1f},{0.497f,0.031f}}){ ds::ray3 r({p.x,p.y,5.f*one},{0,0,-1.f*one});
  auto h=test_mesh(e,true,scn::spatial_mask{f.mask},r,f,std::numeric_limits<float>::infinity(),mode::closest); if(h) printf("%g,%g back %d dist %.7f tri %u bary %.9g %.9g\n",p.x,p.y,h->back_face,h->distance,(unsigned)h->triangle,h->barycentric.x,h->barycentric.y); else puts("none"); }
}
