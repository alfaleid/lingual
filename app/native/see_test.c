#include "ld_win.c"
// A stand-in for Windows' accessibility service: enough objects to walk every path of see_once, counting references.
static int live, fails;
#define OK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
typedef struct { void *v; int refs; int kind; const wchar_t *text; int n; } M; // first field is the vtable
static struct { bool nofocus, secret, focus_text, docs, docpat, texts; int labels; bool fail_top, ranges_fail; int nranges; const wchar_t *text; } W;
static M *mk(void *v, int kind, const wchar_t *t, int n) { M *m = calloc(1, sizeof *m); m->v = v; m->refs = 1; m->kind = kind; m->text = t; m->n = n; live++; return m; }
static ULONG STDMETHODCALLTYPE rel(void *p) { M *m = p; if (m->refs <= 0) { printf("FAIL double release kind %d\n", m->kind); fails++; return 0; } if (--m->refs == 0) live--; return m->refs; }
static IUIAutomationVtbl vUi; static IUIAutomationElementVtbl vEl; static IUIAutomationElementArrayVtbl vEa; static IUIAutomationTextPatternVtbl vTp;
static IUIAutomationTextRangeArrayVtbl vRa; static IUIAutomationTextRangeVtbl vR; static IUIAutomationConditionVtbl vC; static IUIAutomationCacheRequestVtbl vCr;
enum { FOCUS = 1, TOP, DOC, TEXTEL, LABEL, CDOC, CTEXT, CPLAIN };
static HRESULT STDMETHODCALLTYPE focused(IUIAutomation *u, IUIAutomationElement **o) { (void)u; if (W.nofocus) { *o = NULL; return E_FAIL; } *o = (void *)mk(&vEl, FOCUS, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE fromh(IUIAutomation *u, UIA_HWND h, IUIAutomationElement **o) { (void)u; (void)h; if (W.fail_top) { *o = NULL; return E_FAIL; } *o = (void *)mk(&vEl, TOP, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE prop(IUIAutomation *u, PROPERTYID p, VARIANT x, IUIAutomationCondition **o) { (void)u; int k = p == UIA_ControlTypePropertyId && x.lVal == UIA_DocumentControlTypeId ? CDOC : p == UIA_IsTextPatternAvailablePropertyId ? CTEXT : CPLAIN; *o = (void *)mk(&vC, k, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE both(IUIAutomation *u, IUIAutomationCondition *a, IUIAutomationCondition *b, IUIAutomationCondition **o) { (void)u; (void)b; *o = (void *)mk(&vC, ((M *)a)->kind, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE cache(IUIAutomation *u, IUIAutomationCacheRequest **o) { (void)u; *o = (void *)mk(&vCr, 0, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE addp(IUIAutomationCacheRequest *u, PROPERTYID p) { (void)u; OK(p == UIA_NamePropertyId); return S_OK; }
static HRESULT STDMETHODCALLTYPE ispw(IUIAutomationElement *e, BOOL *b) { *b = ((M *)e)->kind == FOCUS && W.secret; return S_OK; }
static HRESULT STDMETHODCALLTYPE patas(IUIAutomationElement *e, PATTERNID p, REFIID i, void **o) { int k = ((M *)e)->kind; OK(p == UIA_TextPatternId && IsEqualGUID(i, &k_IID_UiaText)); *o = NULL; if ((k == FOCUS && W.focus_text) || (k == DOC && W.docpat) || k == TEXTEL) *o = mk(&vTp, k, NULL, 0); return S_OK; } // success with nothing, as Windows does
static HRESULT STDMETHODCALLTYPE find(IUIAutomationElement *e, enum TreeScope s, IUIAutomationCondition *c, IUIAutomationElementArray **o) { (void)e; (void)s; int k = ((M *)c)->kind; int n = k == CDOC ? (W.docs ? 2 : 0) : k == CTEXT ? (W.texts ? 30 : 0) : 0; *o = n ? (void *)mk(&vEa, k == CDOC ? DOC : TEXTEL, NULL, n) : NULL; return S_OK; }
static HRESULT STDMETHODCALLTYPE findc(IUIAutomationElement *e, enum TreeScope s, IUIAutomationCondition *c, IUIAutomationCacheRequest *r, IUIAutomationElementArray **o) { (void)e; (void)s; (void)c; (void)r; *o = (void *)mk(&vEa, LABEL, NULL, W.labels); return S_OK; }
static HRESULT STDMETHODCALLTYPE cname(IUIAutomationElement *e, BSTR *b) { (void)e; static int i; *b = i++ % 3 ? SysAllocString(L"Sophie Tremblay") : i % 2 ? NULL : SysAllocString(L""); return S_OK; }
static HRESULT STDMETHODCALLTYPE ealen(IUIAutomationElementArray *a, int *n) { *n = ((M *)a)->n; return S_OK; }
static HRESULT STDMETHODCALLTYPE eaget(IUIAutomationElementArray *a, int i, IUIAutomationElement **o) { (void)i; *o = (void *)mk(&vEl, ((M *)a)->kind, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE vis(IUIAutomationTextPattern *t, IUIAutomationTextRangeArray **o) { (void)t; if (W.ranges_fail) { *o = NULL; return UIA_E_ELEMENTNOTAVAILABLE; } *o = (void *)mk(&vRa, 0, NULL, W.nranges); return S_OK; }
static HRESULT STDMETHODCALLTYPE selx(IUIAutomationTextPattern *t, IUIAutomationTextRangeArray **o) { (void)t; *o = (void *)mk(&vRa, 0, NULL, 1); return S_OK; }
static HRESULT STDMETHODCALLTYPE ralen(IUIAutomationTextRangeArray *a, int *n) { *n = ((M *)a)->n; return S_OK; }
static HRESULT STDMETHODCALLTYPE raget(IUIAutomationTextRangeArray *a, int i, IUIAutomationTextRange **o) { (void)a; (void)i; *o = (void *)mk(&vR, 0, NULL, 0); return S_OK; }
static HRESULT STDMETHODCALLTYPE rtext(IUIAutomationTextRange *r, int max, BSTR *b) { (void)r; OK(max == SEE_CAP); *b = SysAllocString(W.text); return S_OK; }
static const char *go(IUIAutomation *ui, Seen *o, bool *caret) { o->n = 0; for (int i = 0; i < SEE_CAP + 2; i++) o->s[i] = 0xEEEE; o->s[0] = 0; const char *h = see_once(ui, (HWND)1, o, caret, now_ms() + 3000); OK(live == 1); OK(o->n < SEE_CAP); OK(o->s[o->n] == 0); OK(wcslen(o->s) == o->n); return h; }
int main(void) {
    vUi.GetFocusedElement = focused; vUi.ElementFromHandle = fromh; vUi.CreatePropertyCondition = prop; vUi.CreateAndCondition = both; vUi.CreateCacheRequest = cache;
    #define R(v) v.Release = (void *)rel
    R(vUi); R(vEl); R(vEa); R(vTp); R(vRa); R(vR); R(vC); R(vCr);
    vCr.AddProperty = addp; vEl.get_CurrentIsPassword = ispw; vEl.GetCurrentPatternAs = patas; vEl.FindAll = find; vEl.FindAllBuildCache = findc; vEl.get_CachedName = cname;
    vEa.get_Length = ealen; vEa.GetElement = eaget; vTp.GetVisibleRanges = vis; vTp.GetSelection = selx; vRa.get_Length = ralen; vRa.GetElement = raget; vR.GetText = rtext;
    IUIAutomation *ui = (void *)mk(&vUi, 0, NULL, 0);
    Seen o = {calloc(SEE_CAP + 2, sizeof(wchar_t)), 0};
    bool caret;
    static wchar_t big[70000]; for (int i = 0; i < 69999; i++) big[i] = i % 7 ? L'é' : L' ';
    const wchar_t *hi = L"Ask Sophie Tremblay about words_tests.blood";
    #define SET(...) memset(&W, 0, sizeof W); W = (typeof(W)){__VA_ARGS__}
    SET(.docs = true, .docpat = true, .focus_text = true, .nranges = 8, .text = hi);
    OK(!strcmp(go(ui, &o, &caret), "document")); OK(caret); OK(o.n > 300); OK(wcsstr(o.s, L"words_tests"));
    SET(.secret = true, .docs = true, .docpat = true, .nranges = 8, .text = hi);
    OK(!strcmp(go(ui, &o, &caret), "password")); OK(o.n == 0); OK(!caret);
    SET(.docs = true, .docpat = false, .texts = true, .nranges = 1, .text = hi);
    OK(!strcmp(go(ui, &o, &caret), "document")); OK(o.n > 0);
    SET(.labels = 5000); OK(!strcmp(go(ui, &o, &caret), "labels")); OK(o.n > 1000);
    SET(.nofocus = true); OK(!strcmp(go(ui, &o, &caret), "")); OK(o.n == 0);
    SET(.fail_top = true); OK(!strcmp(go(ui, &o, &caret), "")); 
    SET(.docs = true, .docpat = true, .ranges_fail = true, .labels = 9); OK(!strcmp(go(ui, &o, &caret), "labels"));
    SET(.docs = true, .docpat = true, .nranges = 900, .text = big); OK(!strcmp(go(ui, &o, &caret), "document")); OK(o.n > SEE_CAP - 10);
    SET(.docs = true, .docpat = true, .nranges = 3, .text = L""); OK(!strcmp(go(ui, &o, &caret), "")); OK(o.n == 0);
    printf("%s, %d failures\n", fails ? "BAD" : "ALL OK", fails);
    return fails;
}
