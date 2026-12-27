#include <stdio.h>
#include <stdlib.h>
#include "main/texcompress_etc.c"
float _mesa_ubyte_to_float_color_tab[256];
static const struct {int f,bs;} F[]={{MESA_FORMAT_ETC2_RGB8,8},{MESA_FORMAT_ETC2_SRGB8,8},{MESA_FORMAT_ETC2_RGB8_PUNCHTHROUGH_ALPHA1,8},{MESA_FORMAT_ETC2_SRGB8_PUNCHTHROUGH_ALPHA1,8},{MESA_FORMAT_ETC2_RGBA8_EAC,16},{MESA_FORMAT_ETC2_SRGB8_ALPHA8_EAC,16},{MESA_FORMAT_ETC2_R11_EAC,8},{MESA_FORMAT_ETC2_SIGNED_R11_EAC,8},{MESA_FORMAT_ETC2_RG11_EAC,16},{MESA_FORMAT_ETC2_SIGNED_RG11_EAC,16}};
int main(void){ FILE*d=fopen("data.bin","wb"),*r=fopen("ref.bin","wb"); srandom(7); for(int i=0;i<256;i++)_mesa_ubyte_to_float_color_tab[i]=i/255.0f;
 static const int sz[][2]={{256,256},{60,44},{30,22},{15,11}};
 for(int i=0;i<10;i++){ compressed_fetch_func fn=_mesa_get_etc_fetch_func(F[i].f);
  for(int s=0;s<4;s++) for(int l=0;l<(s?2:1);l++){ int w=sz[s][0],h=sz[s][1],n=((w+3)/4)*((h+3)/4)*F[i].bs; unsigned char*b=malloc(n); for(int k=0;k<n;k++)b[k]=random()>>8; fwrite(b,1,n,d);
   for(int y=0;y<h;y++)for(int x=0;x<w;x++){float t[4]={0,0,0,1}; fn(b,w,x,y,t); /* the signed fetchers read their result as unsigned; undo that */ if(i==7||i==9)for(int c=0;c<2;c++){if(t[c]>1.00001f)t[c]-=65536/32767.0f; if(t[c]<-1)t[c]=-1;} fwrite(t,4,4,r);} } } return 0;}
