extern double combine(long,long,long,long,long,long,double,double,double,double,double,double,double,double);
double lazy_call(void) { return combine(1,2,3,4,5,6,1.,2.,3.,4.,5.,6.,7.,8.); }
#ifdef MISSING
extern void missing_function(void);
void trigger_missing(void) { missing_function(); }
#endif
