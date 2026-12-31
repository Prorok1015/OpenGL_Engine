#include <snk/common/ds/ds_bvh.hpp>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
using namespace ds;
int main(int, char** argv){
 std::ifstream in(argv[1],std::ios::binary); std::vector<char> d((std::istreambuf_iterator<char>(in)),{});
 std::vector<float> v(68488/4); std::memcpy(v.data(),d.data()+16,68488); std::vector<unsigned> ix(26496/4); std::memcpy(ix.data(),d.data()+68512,26496);
 auto P=[&](unsigned i){return glm::vec3(v[i*14],v[i*14+1],v[i*14+2]);};
 std::vector<bvh<unsigned>::item> items; for(unsigned i=0;i<ix.size();i+=3){ aabb3 b; for(int k=0;k<3;k++){auto p=P(ix[i+k]); b=aabb3{glm::min(b.min,p),glm::max(b.max,p)};} items.push_back({b,i}); }
 bvh<unsigned> tree(items); volatile float one=1.f; glm::mat4 world(one), inv=glm::inverse(world);
 auto cast=[&](glm::vec3 wo,glm::vec3 wd){ ray3 r(glm::vec3(inv*glm::vec4(wo,1.f)),glm::vec3(inv*glm::vec4(wd,0.f))); float best=1e30f; int back=-1;
  tree.traverse_ray(r,best,[&](std::uint32_t,const unsigned& i,float){ auto h=ray_triangle(r.origin,r.direction,P(ix[i]),P(ix[i+1]),P(ix[i+2]),false,best); if(h){best=h->t;back=h->back_face;} return bvh_ray_action{best,false};}); return back; };
 printf("(0,0): back %d\n",cast({0,0,5*one},{0,0,-one}));
 int n=0,crack=0,none=0; for(unsigned i=0;i<v.size()/14;i++){auto p=P(i),m=glm::normalize(p); for(int k=0;k<8;k++){ glm::vec3 dir=-m+glm::vec3((k&1)?.3f:-.3f,(k&2)?.2f:-.2f,(k&4)?.25f:-.25f); if(k==0)dir=-m; if(glm::dot(dir,m)>=-.1f)continue; int r=cast(p-dir*3.f,glm::normalize(dir)); n++; crack+=r==1; none+=r<0; }}
 printf("vertex rays %d crack %d none %d\n",n,crack,none);
 int bad=0,tot=0; for(int a=-49;a<=49;a++)for(int b=-49;b<=49;b++){ float x=a*.01f,y=b*.01f; if(x*x+y*y>.24f)continue; tot++; if(cast({x,y,5},{0,0,-1})!=0)bad++; } printf("grid of round numbers %d, wrong %d\n",tot,bad);
}
