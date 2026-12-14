import zipfile, re, sys, xml.etree.ElementTree as ET
NS={'m':'http://schemas.openxmlformats.org/spreadsheetml/2006/main'}
def read(path):
    z=zipfile.ZipFile(path)
    ss=[]
    if 'xl/sharedStrings.xml' in z.namelist():
        r=ET.fromstring(z.read('xl/sharedStrings.xml'))
        for si in r.findall('m:si',NS):
            ss.append(''.join(t.text or '' for t in si.iter('{http://schemas.openxmlformats.org/spreadsheetml/2006/main}t')))
    wb=ET.fromstring(z.read('xl/workbook.xml'))
    sheets=[(s.get('name'),s.get('{http://schemas.openxmlformats.org/officeDocument/2006/relationships}id')) for s in wb.iter('{http://schemas.openxmlformats.org/spreadsheetml/2006/main}sheet')]
    rels={}
    if 'xl/_rels/workbook.xml.rels' in z.namelist():
        rr=ET.fromstring(z.read('xl/_rels/workbook.xml.rels'))
        for e in rr: rels[e.get('Id')]=e.get('Target')
    out={}
    for name,rid in sheets:
        tgt=rels.get(rid,'')
        p='xl/'+tgt.lstrip('/').replace('xl/','')
        if p not in z.namelist(): 
            cand=[n for n in z.namelist() if n.endswith(tgt.split('/')[-1])]
            if not cand: continue
            p=cand[0]
        root=ET.fromstring(z.read(p))
        rows=[]
        for row in root.iter('{http://schemas.openxmlformats.org/spreadsheetml/2006/main}row'):
            cells=[]
            for c in row.findall('m:c',NS):
                v=c.find('m:v',NS); t=c.get('t')
                if v is None:
                    isn=c.find('m:is',NS)
                    val=''.join(x.text or '' for x in isn.iter('{http://schemas.openxmlformats.org/spreadsheetml/2006/main}t')) if isn is not None else ''
                elif t=='s': val=ss[int(v.text)] if int(v.text)<len(ss) else ''
                else: val=v.text or ''
                cells.append(val.strip())
            if any(cells): rows.append(cells)
        out[name]=rows
    return out
if __name__=='__main__':
    d=read(sys.argv[1])
    print('SHEETS:', list(d.keys()))
    lim=int(sys.argv[2]) if len(sys.argv)>2 else 8
    for k,v in d.items():
        print('\n===== ',k,' rows=',len(v))
        for r in v[:lim]: print(' | '.join(r)[:260])
