/* SPDX-License-Identifier: GPL-3.0-or-later
 * Sparse CPU oracle for the 10-bit BL/EL -> 12-bit Master reference path.
 * Integer equations from CB1 tests/reference/dovi_master_reference.py,
 * TOP_LEFT phase from CB1 tests/master_reference.c. Reads decoded AVFrames and
 * raw parsed RPU, never a renderer intermediate to calculate the expected code.
 * This test is not an independent Dolby-certified reference decoder.
 */
static int v8_min(int a,int b){return a<b?a:b;}
static int v8_max(int a,int b){return a>b?a:b;}
static int v8_cl(int n,int a,int b){return v8_min(b,v8_max(a,n));}
static int v8_s(const AVFrame *f,int c,int x,int y){
    int w=(f->width+!!c)>>!!c,h=(f->height+!!c)>>!!c;
    if(f->format==AV_PIX_FMT_P010LE){
        const uint8_t *p=f->data[!!c]+(ptrdiff_t)v8_cl(y,0,h-1)*f->linesize[!!c]+(c?4*v8_cl(x,0,w-1)+2*(c-1):2*v8_cl(x,0,w-1));
        return (p[0]+256*p[1])>>6;
    }
    const uint8_t *p=f->data[c]+(ptrdiff_t)v8_cl(y,0,h-1)*f->linesize[c]+2*v8_cl(x,0,w-1);
    return p[0]+256*p[1];
}
static int v8_el_v(const AVFrame *f,int c,int x,int y){
    static const int wy[2][4]={{-3,29,111,-9},{-9,111,29,-3}};
    static const int wc[2][2]={{64,192},{192,64}};
    int n=y/2,odd=y&1,v=0,k=c?8:7;
    for(int i=0;i<(c?2:4);i++)v+=(c?wc[odd][i]:wy[odd][i])*v8_s(f,c,x,n+odd+i-(c?1:2));
    return v8_cl((v+(1<<(k-1)))>>k,0,65535);
}
static int v8_el(const AVFrame *f,int c,int x,int y,bool scale){
    if(!scale)return v8_s(f,c,x,y);if(!(x&1))return v8_el_v(f,c,x/2,y);
    static const int wx[]={22,94,-524,2456,2456,-524,94,22};
    int v=2048;for(int i=0;i<8;i++)v+=wx[i]*v8_el_v(f,c,x/2-3+i,y);
    return v8_cl(v>>12,0,65535);
}
static int v8_grid(const AVFrame *b,const AVFrame *e,const AVDOVIMetadata *md,int c,int x,int y){
    const AVDOVIDataMapping *m=av_dovi_get_mapping(md);const AVDOVIRpuDataHeader *h=av_dovi_get_header(md);
    const AVDOVIReshapingCurve *curve=&m->curves[c];int a[3]={0,0,0};
    if(c){x=v8_cl(x,0,(b->width-1)/2);y=v8_cl(y,0,(b->height-1)/2);
        int sum=0;for(int row=0;row<2;row++)sum+=(v8_s(b,0,x*2-1,y*2+row)+2*v8_s(b,0,x*2,y*2+row)+v8_s(b,0,x*2+1,y*2+row)+2)>>2;
        a[0]=(sum+1)>>1;a[1]=v8_s(b,1,x,y);a[2]=v8_s(b,2,x,y);
    }else a[0]=v8_s(b,0,x,y);
    for(int i=0;i<3;i++)a[i]=v8_cl(a[i],m->curves[i].pivots[0],m->curves[i].pivots[m->curves[i].num_pivots-1]);
    int p=0;while(p+2<curve->num_pivots&&a[c]>=curve->pivots[p+1])p++;
    __int128 total=0;int64_t sample=a[c];
    if(curve->mapping_idc[p]==AV_DOVI_MAPPING_POLYNOMIAL){
        int64_t terms[]={1<<20,sample<<10,sample*sample};
        for(int j=0;j<=curve->poly_order[p];j++)total+=(__int128)terms[j]*curve->poly_coef[p][j];
    }else{
        int64_t t[]={a[0]<<10,a[1]<<10,a[2]<<10,a[0]*a[1],a[0]*a[2],a[1]*a[2],((int64_t)a[0]*a[1]*a[2])>>10};
        total=(__int128)curve->mmr_constant[p]*(1<<20);
        for(int j=0;j<7;j++){int64_t term=t[j];for(int k=0;k<curve->mmr_order[p];k++){total+=(__int128)term*curve->mmr_coef[p][k][j];term=term*t[j]>>20;}}
    }
    int64_t v=total>0?(int64_t)(total>>(4+h->coef_log2_denom)):0;if(v>65535)v=65535;
    const AVDOVINLQParams *q=&m->nlq[c];int64_t delta=v8_el(e,c,x,y,h->el_spatial_resampling_filter_flag!=0)-q->nlq_offset;
    if(delta){int sign=delta<0?-1:1;__int128 r=(__int128)(2*delta-sign)*q->linear_deadzone_slope+(__int128)sign*2*q->linear_deadzone_threshold;
        __int128 bound=(__int128)q->vdr_in_max*2;if(r>bound)r=bound;if(r< -bound)r= -bound;
        int shift=h->coef_log2_denom-15;v+=(int64_t)(shift>=0?r>>shift:r*((__int128)1<<-shift));}
    return v8_cl((int)((v+8)>>4),0,4095);
}
static int v8_cpu(const AVFrame *b,const AVFrame *e,const AVDOVIMetadata *m,int c,int x,int y,bool top){
    if(!c)return v8_grid(b,e,m,0,x,y);
    int t[8];for(int i=0;i<8;i++)t[i]=v8_grid(b,e,m,c,x/2,y/2+i-4+(top?1:(y&1)));
    if(top&&!(y&1))return t[3];
    int lo=v8_min(t[3],t[4]),hi=v8_max(t[3],t[4]),v;
    if(top){int d=v8_max(abs(t[3]-t[4]),v8_max(abs(t[1]-t[2]),abs(t[6]-t[5])));
        if(t[2]<t[3]&&t[5]<t[4])hi+=v8_min(d,v8_min(t[3]-t[2],t[4]-t[5]));
        if(t[2]>t[3]&&t[5]>t[4])lo-=v8_min(d,v8_min(t[2]-t[3],t[5]-t[4]));
        int sum=9*(t[1]+t[6])-50*(t[2]+t[5])+225*(t[3]+t[4]);v=(int)round(sum/368.);
    }else{
        static const int w[2][6]={{2,-12,65,222,-25,4},{4,-25,222,65,-12,2}};
        int sum=128,r=0,f=0;for(int i=0;i<6;i++)sum+=w[y&1][i]*t[i+1];
        int dif[7];for(int i=0;i<7;i++){dif[i]=abs(t[i+1]-t[i]);r+=v8_max(0,t[i+1]-t[i]);f+=v8_max(0,t[i]-t[i+1]);}
        int margin=v8_min(v8_min(r,f),v8_max(dif[3],v8_max(v8_min(dif[1],dif[5]),v8_min(dif[0],dif[6]))));lo-=margin;hi+=margin;v=sum>>8;
    }return v8_cl(v8_cl(v,lo,hi),0,4095);
}
static bool v8_oracle(const AVFrame *bl,const AVFrame *el,const AVDOVIMetadata *m,
                      const D3D11_MAPPED_SUBRESOURCE *raw,bool top){
    const AVDOVIRpuDataHeader *h=av_dovi_get_header(m);
    if(h->el_bit_depth!=10||h->bl_bit_depth!=10||h->vdr_bit_depth!=12||
       (bl->format!=AV_PIX_FMT_YUV420P10LE&&bl->format!=AV_PIX_FMT_P010LE)||
       (el->format!=AV_PIX_FMT_YUV420P10LE&&el->format!=AV_PIX_FMT_P010LE))return false;
    uint32_t rng=0x11ABCDEF;unsigned bad=0,sum[3]={0},maximum[3]={0},mismatches[3]={0},nonswappable=0;
    unsigned minc[3]={4095,4095,4095},maxc[3]={0};
    for(int i=0;i<512;i++){
        rng=rng*1664525u+1013904223u;int x=(uint64_t)rng*bl->width>>32;
        rng=rng*1664525u+1013904223u;int y=(uint64_t)rng*bl->height>>32;
        if(i<32){x=(i&4)?bl->width-1-(i&3):(i&3);y=(i&16)?bl->height-1-((i>>2)&3):((i>>2)&3);}
        const float *row=(const float*)((const uint8_t*)raw->pData+y*raw->RowPitch);
        int actual[3],want[3];for(int c=0;c<3;c++){int chan=v8_test_swap&&c?3-c:c;float z=row[4*x+chan];if(!isfinite(z)||z<0.f||z>1.f)return false;actual[c]=(int)floorf(z*4095.f+.5f);want[c]=v8_cpu(bl,el,m,c,x,y,top!=v8_test_wrong_phase);
            unsigned d=abs(actual[c]-want[c]);if(d&&bad++<6)fprintf(stderr,"v8 mismatch (x=%d,y=%d,c=%d,diff=%d)\n",x,y,c,actual[c]-want[c]);
            mismatches[c]+=!!d;sum[c]+=d;if(d>maximum[c])maximum[c]=d;
            if(want[c]<minc[c])minc[c]=want[c];if(want[c]>maxc[c])maxc[c]=want[c];}
        nonswappable+=want[1]!=want[2];}
    printf("V8_P5 pts=%"PRId64" phase=%s samples=512 max=%u/%u/%u sum=%u/%u/%u differing=%u/%u/%u swap_negative=%u range=%u:%u/%u:%u/%u:%u\n",bl->best_effort_timestamp,top?"TOP_LEFT":"LEFT",maximum[0],maximum[1],maximum[2],sum[0],sum[1],sum[2],mismatches[0],mismatches[1],mismatches[2],nonswappable,minc[0],maxc[0],minc[1],maxc[1],minc[2],maxc[2]);
    return !bad && nonswappable>0;
}
