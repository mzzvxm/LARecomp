// GT7 HLSL against a double-precision reference, including ICtCp conversions.
// Reference: Polyphony Digital Inc., MIT; see LICENSES/gt7_mit.txt.
#include "warp_shader_harness.h"
#include "hdr_tonemap_rules.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>

namespace {
constexpr char kShader[] = R"(
#include "tone_curve_gt7.hlsli"
StructuredBuffer<uint> inputs : register(t0);
RWStructuredBuffer<uint> outputs : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 6;
  float3 rgb = asfloat(uint3(inputs[i], inputs[i+1], inputs[i+2]));
  float3 mapped = ToneGt7(rgb, asfloat(inputs[i+3]), asfloat(inputs[i+4]), asfloat(inputs[i+5]));
  for (uint c = 0; c < 3; ++c) outputs[id.x*3+c] = asuint(mapped[c]);
}
)";
using V = std::array<double, 3>;
struct Case { V rgb; double exposure, peak, paper; bool neutral; double target = 0; };
constexpr double k709to2020[3][3] = {{0.627404, 0.329283, 0.043313}, {0.069097, 0.919540, 0.011362}, {0.016391, 0.088013, 0.895595}};
constexpr double k2020to709[3][3] = {{1.660491, -0.587641, -0.072850}, {-0.124550, 1.132900, -0.008350}, {-0.018151, -0.100579, 1.118730}};
constexpr double kLms[3][3] = {{1688.0/4096, 2146.0/4096, 262.0/4096}, {683.0/4096, 2951.0/4096, 462.0/4096}, {99.0/4096, 309.0/4096, 3688.0/4096}};
V Matrix(const double (&m)[3][3], V v) {
  V r{}; for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) r[i] += m[i][j] * v[j]; return r;
}
double Smooth(double x, double a, double b) { double t = std::clamp((x-a)/(b-a), 0.0, 1.0); return t*t*(3-2*t); }
double Curve(double x, double peak, double mid) {
  x = std::max(x, 0.0); constexpr double k = (0.444-1)/(0.25-1);
  if (x < 0.444 * peak) {
    double w = Smooth(x, 0, mid);
    return (1-w) * mid * std::pow(x/mid, 1.28) + w*x;
  }
  return peak * (0.444+k) - peak*k*std::exp((0.444-x/peak)/k);
}
double Pq(double x) {
  const double p = std::pow(std::max(x, 0.0)/100, 2610.0/16384);
  return std::pow((3424.0/4096 + (2413.0/128)*p)/(1+(2392.0/128)*p), 2523.0/32);
}
double UnPq(double x) {
  const double p = std::pow(std::clamp(x, 0.0, 1.0), 32.0/2523);
  return 100*std::pow(std::max(p-3424.0/4096, 0.0)/((2413.0/128)-(2392.0/128)*p), 16384.0/2610);
}
V ToIctcp(V rgb) {
  V p = Matrix(kLms, rgb); for (double& x : p) x = Pq(x);
  return {(p[0]+p[1])/2, (6610*p[0]-13613*p[1]+7003*p[2])/4096,
          (17933*p[0]-17390*p[1]-543*p[2])/4096};
}
V FromIctcp(V c) {
  V p{c[0]+0.00860904*c[1]+0.11103*c[2], c[0]-0.00860904*c[1]-0.11103*c[2],
      c[0]+0.560031*c[1]-0.320627*c[2]};
  for (double& x : p) x = UnPq(x);
  V rgb{3.43661*p[0]-2.50645*p[1]+0.0698454*p[2], -0.79133*p[0]+1.9836*p[1]-0.192271*p[2],
        -0.0259499*p[0]-0.0989137*p[1]+1.12486*p[2]};
  for (double& x : rgb) x = std::max(x, 0.0); return rgb;
}
V Reference(const Case& t) {
  double unit = t.paper/100, peak = t.peak*unit, midpoint = 0.538*t.paper/250;
  V color = t.rgb; for (double& x : color) x = std::max(x, 0.0);
  color = Matrix(k709to2020, color); for (double& x : color) x = std::max(x*t.exposure*unit, 0.0);
  V ucs = ToIctcp(color), skew = color; for (double& x : skew) x = Curve(x, peak, midpoint);
  V bent = ToIctcp(skew); const double peak_i = ToIctcp({peak,peak,peak})[0];
  const double chroma = 1-Smooth(ucs[0]/peak_i, 0.98, 1.16);
  V scaled = FromIctcp({bent[0], ucs[1]*chroma, ucs[2]*chroma});
  V result{}; for (int i=0;i<3;++i) result[i] = std::min(0.4*skew[i]+0.6*scaled[i],peak)/unit;
  result = Matrix(k2020to709, result); for (double& x : result) x = std::clamp(x, 0.0, t.peak);
  return result;
}
double Exposure(double grey, double peak, double paper) {
  const double unit = paper/100, p = peak*unit, mid = 0.538*paper/250;
  double low = 0, high = 8*p+mid;
  for (int i=0;i<100;++i) { double x=(low+high)/2; (Curve(x,p,mid) < grey*unit ? low : high)=x; }
  return (low+high)/(2*0.18*unit);
}
uint32_t Bits(double x) { return std::bit_cast<uint32_t>(float(x)); }
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    const double grey = 0.18*(1+0.18/4)/1.18;
    std::vector<Case> cases;
    for (const auto [peak,paper] : {std::array{1.0,100.0}, std::array{4.0,200.0}}) {
      const double exposure = mcla::gpu::hdr_tonemap_rules::Gt7Exposure(grey,peak,paper);
      cases.push_back({{0,0,0},exposure,peak,paper,true});
      for (int i=0;i<=128;++i) { double x=std::exp2(-16.0+i*28.0/128); cases.push_back({{x,x,x},exposure,peak,paper,true}); }
      cases.push_back({{0.18,0.18,0.18},exposure,peak,paper,false});
      for (double white : {1.0,16.0}) {
        const double target=0.18*(1+0.18/white)/1.18;
        cases.push_back({{0.18,0.18,0.18},mcla::gpu::hdr_tonemap_rules::Gt7Exposure(target,peak,paper),peak,paper,false,target});
      }
      for (V color : {V{1,0,0}, V{0,1,0}, V{0,0,1}, V{1,1,0}, V{0,1,1}, V{1,0,1}})
        for (double scale : {0.18,1.0,4.0,16.0,64.0}) {
          V sample=color; for (double& x : sample) x*=scale; cases.push_back({sample,exposure,peak,paper,false});
        }
    }
    std::vector<uint32_t> input, output(cases.size()*3);
    for (const Case& c : cases) { for (double x : c.rgb) input.push_back(Bits(x)); input.push_back(Bits(c.exposure)); input.push_back(Bits(c.peak)); input.push_back(Bits(c.paper)); }
    if (!warp_test::Run(gpu,kShader,input,output,uint32_t(cases.size()))) { std::puts("SKIP: WARP or shader model 6.0 unavailable; 0 checks"); return 0; }
    unsigned checks=0, failed=0, hues=0; V previous{-1,-1,-1}; double last_peak=0,max_error=0,max_hue=0;
    const auto check=[&](bool ok,const char* what,size_t index) { ++checks; if(!ok) { ++failed; std::printf("FAIL: %s case %zu\n",what,index); } };
    for (const auto [peak,paper] : {std::array{1.0,100.0}, std::array{4.0,200.0}})
      for (double white : {1.0,4.0,16.0}) {
      const double target=0.18*(1+0.18/white)/1.18;
      check(std::abs(mcla::gpu::hdr_tonemap_rules::Gt7Exposure(target,peak,paper) - Exposure(target,peak,paper)) < 1e-10,
            "CPU exposure calibration",cases.size());
      }
    for (size_t i=0;i<cases.size();++i) {
      const Case& c=cases[i]; V got{}; for(int j=0;j<3;++j) got[j]=std::bit_cast<float>(output[i*3+j]);
      V expected=Reference(c);
      for(int j=0;j<3;++j) { double e=std::abs(got[j]-expected[j]); max_error=std::max(max_error,e); check(std::isfinite(got[j]) && e<=0.002*c.peak,"CPU reference",i); check(got[j]>=0 && got[j]<=c.peak,"bounded output",i); }
      if(c.neutral) {
        if(c.peak!=last_peak) { previous={-1,-1,-1}; last_peak=c.peak; }
        for(int j=0;j<3;++j) { check(got[j]+1e-5>=previous[j],"neutral monotonic",i); previous[j]=got[j]; }
        if(c.rgb[0]==0) check(got[0]==0 && got[1]==0 && got[2]==0,"black",i);
        if(c.rgb[0]>=4096) for(int j=0;j<3;++j) check(std::abs(got[j]-c.peak)<0.002*c.peak,"reaches peak",i);
      } else if(c.rgb[0]==0.18 && c.rgb[1]==0.18 && c.rgb[2]==0.18) {
        for(int j=0;j<3;++j) check(std::abs(got[j]-(c.target > 0 ? c.target : grey))<0.002*c.peak,"matched mid-grey",i);
      } else {
        V input_color=Matrix(k709to2020,c.rgb), output_color=Matrix(k709to2020,got);
        for(double& x : input_color) x*=c.paper/100; for(double& x : output_color) x*=c.paper/100;
        V a=ToIctcp(input_color), b=ToIctcp(output_color);
        if(std::hypot(a[1],a[2])>=0.02 && std::hypot(b[1],b[2])>=0.02) {
          double degrees=std::abs(std::atan2(a[1]*b[2]-a[2]*b[1],a[1]*b[1]+a[2]*b[2]))*180/std::numbers::pi;
          // Baseline 54.606 degrees; allow 5.394 degrees for float and adapter variation.
          max_hue=std::max(max_hue,degrees); ++hues; check(degrees<=60,"ICtCp hue drift",i);
        }
      }
    }
    check(hues>0,"nonempty hue samples",cases.size());
    std::printf("GT7: %u checks, %u failed; max reference error %.8f; ICtCp max hue drift %.3f degrees over %u samples (chroma >= 0.02, limit 60 degrees)\n",checks,failed,max_error,max_hue,hues);
    return failed?1:0;
  } catch(const std::exception& e) { std::printf("FAIL: %s\n",e.what()); return 1; }
}
