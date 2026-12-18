from reportlab.lib import colors
from reportlab.lib.enums import TA_LEFT
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.units import mm
from reportlab.platypus import SimpleDocTemplate, Paragraph, Spacer, Table, TableStyle, Preformatted, PageBreak
from reportlab.lib.pagesizes import A4
from xml.sax.saxutils import escape

ink=colors.HexColor('#251f21'); soft=colors.HexColor('#585254'); teal=colors.HexColor('#27675a')
rule=colors.HexColor('#eae9ea'); pale=colors.HexColor('#edf5f2'); sand=colors.HexColor('#f4efec')
styles={
 'label':ParagraphStyle('label', fontName='Helvetica-Bold', fontSize=9, leading=12,textColor=teal, spaceAfter=5),
 'title':ParagraphStyle('title', fontName='Helvetica-Bold',fontSize=27,leading=29,textColor=ink,spaceAfter=8),
 'h':ParagraphStyle('h',fontName='Helvetica-Bold',fontSize=14,leading=17,textColor=ink,spaceBefore=10,spaceAfter=5),
 'body':ParagraphStyle('body',fontName='Helvetica',fontSize=10,leading=13.2,textColor=ink,spaceAfter=6),
 'small':ParagraphStyle('small',fontName='Helvetica',fontSize=9,leading=12,textColor=soft,spaceAfter=5),
 'cell':ParagraphStyle('cell',fontName='Helvetica',fontSize=9.5,leading=12,textColor=ink),
 'mono':ParagraphStyle('mono',fontName='Courier',fontSize=9,leading=12,textColor=ink)}
S=[]
def p(text,kind='body'): return Paragraph(text,styles[kind])
def add(text,kind='body'): S.append(p(text,kind))
def h(text): add(text,'h')
def pre(text):
 t=Table([[Preformatted(text,styles['mono'])]],colWidths=[174*mm]);t.setStyle(TableStyle([('BACKGROUND',(0,0),(-1,-1),sand),('LEFTPADDING',(0,0),(-1,-1),10),('TOPPADDING',(0,0),(-1,-1),7),('BOTTOMPADDING',(0,0),(-1,-1),7)]));S.append(t);S.append(Spacer(1,7))
def table(rows,widths,header=True):
 t=Table([[p(x,'cell') for x in row] for row in rows],colWidths=[x*mm for x in widths]);
 st=[('VALIGN',(0,0),(-1,-1),'TOP'),('LEFTPADDING',(0,0),(-1,-1),8),('RIGHTPADDING',(0,0),(-1,-1),8),('TOPPADDING',(0,0),(-1,-1),4),('BOTTOMPADDING',(0,0),(-1,-1),4),('LINEBELOW',(0,0),(-1,-1),.5,rule)]
 if header: st.append(('BACKGROUND',(0,0),(-1,0),pale))
 t.setStyle(TableStyle(st)); S.append(t)
add('SOC3010 SECTION 003  /  TEAM 07','label')
add('Distributed job runner','title')
add('All 13 local checks passed on Ubuntu 22.04 and 24.04. The team confirmed component ownership on December 18, 2026. The four-container network simulation passed; a two-laptop or two-VM rehearsal remains pending.','small')
h('1. Design in one diagram')
pre('Machine A (Ubuntu)                         Machine B (Ubuntu)\nclient  <--TCP-->  server  <--------TCP-------->  worker\n                  job table, jobs.log            fork /bin/sh -c\n                  out/ID.out files             temp stdout/stderr')
add('For the fair, the worker opens a connection to the server’s non-loopback IPv4 address. The client uses one TCP connection per verb. Local checks used loopback. The additional network simulation used isolated Ubuntu containers; the fair requires two laptops or two VMs.')
h('2. The protocol')
table([
 ('<b>Sender and message</b>','<b>Fields and reply</b>'),
 ('Client: <font name="Courier">C key SUB sec pri cmdhex</font>','Timeout, priority, encoded command. Server replies <font name="Courier">R 0 ID</font> only after journaling.'),
 ('Client: <font name="Courier">C key STATUS ID</font>','Server replies <font name="Courier">R rc text</font> with status or UNKNOWN.'),
 ('Client: <font name="Courier">C key CANCEL ID</font>','Server replies <font name="Courier">R rc text</font> with CANCELLED, ALREADY FINISHED or error.'),
 ('Client: <font name="Courier">C key FETCH ID</font>','Server replies <font name="Courier">DATA n</font> + newline + exactly n raw bytes; <font name="Courier">R rc text</font> for unfinished/unknown jobs.'),
 ('Worker: <font name="Courier">W key K</font>','Register K concurrent slots. Server replies <font name="Courier">READY</font>.'),
 ('Server: <font name="Courier">RUN id sec cmdhex</font>','Dispatch a job; worker later reports <font name="Courier">RESULT</font>.'),
 ('Server: <font name="Courier">STOP id</font>','Request cancellation; worker kills/reaps and reports <font name="Courier">RESULT</font>.'),
 ('Worker: <font name="Courier">RESULT id state detail hex</font>','State, exit code or signal, encoded combined output. Server saves output, journals state; no reply.'),
 ],[83,91])
S.append(Spacer(1,7)); add('Messages are newline-framed; the reader preserves partial reads. Worker message IDs are numeric internally; the client sees the T7- prefix. A dash encodes an empty payload. Only fetch’s length-prefixed raw body is not a line.','small')
h('3. The policy and a trace that proves it')
add('Select the highest effective priority when a worker has a free slot. Jobs gain one point every five seconds up to 9; an older ID wins a tie.')
pre('Actual K=1 trace (base, effective):\nT7-1 blocker     (0, 0)   dispatched first\nT7-3 high        (7, 7)   submitted after T7-2, dispatched second\nT7-2 low         (1, 1)   dispatched third')
add('In a second run, T7-2 (base 0) waited six seconds before T7-3 (base 1) arrived. Both dispatched at effective priority 1, with the older T7-2 first. See evidence/2026-12-18-policy-aging.log.','small')
S.append(PageBreak()); add('SOC3010 SECTION 003  /  TEAM 07','label')
h('4. Part 2: the journal')
pre('SUBMIT id timeout priority command_hex\nSTATE id state_number detail')
add('The server holds the job-table mutex, appends a line with the provided fsync-based journal helper, then changes memory and replies. On terminal results, it fsyncs the output file, renames it, fsyncs the output directory, then appends the terminal state.')
add('On restart, journal_open trims an incomplete tail. Replay applies complete lines without re-appending them, restores the next ID from the largest saved ID, and journals a transition back to QUEUED for each recovered RUNNING job. Completed state and output are retained. A command that charges an order must not be repeated: a crash after the charge but before the terminal record could cause a second charge.')
add('Real local crash test: T7-1 was DONE, T7-2 RUNNING and T7-3 QUEUED before SIGKILL. After restart and reconnecting the worker, all three reached DONE 0; the two checked outputs matched, and T7-4 was the next ID.','small')
h('5. One real failure')
add('In a startup-order test, the worker started 150 ms before the server. The first worker exited with code 3 because it tried only once, before the server was listening. This matters when the two programs are launched back-to-back.')
pre('Before: worker: cannot connect to 127.0.0.1:5000\nAfter:  worker: connected to 127.0.0.1:5000, K=1')
add('The fix was a bounded startup retry in worker.c. The same delayed-server test passed after the change. The full local reproduction then passed 13/13 rows. The logs are in evidence/. This is not the professor’s grader.','small')
h('6. Who owns what')
table([('<b>Role</b>','<b>Owner</b>')]+list(zip( ['Team lead (also owns a component)','Protocol and client','Scheduler and policy','Worker and limits','Durability and recovery','Operations and report','Testing and load'], ['Abdulqodir','Abduazim','Abdulqodir','Komronbek','Muhammadali','Solihbek','Javohir'])),[87,87])
S.append(Spacer(1,10)); add('<b>AI assistance:</b> Instinct drafted the reference implementation, tests and report and ran initial checks. Claude Code independently ran Ubuntu and simulated network checks. Codex checked the briefs and header, reran all 13 rows and tested priority aging, and prepared the submission. Team members confirmed the assignments and are responsible for their components.','small')

def footer(c, doc):
 c.setStrokeColor(rule);c.line(18*mm,15*mm,192*mm,15*mm);c.setFont('Helvetica',8);c.setFillColor(soft);c.drawString(18*mm,10*mm,'Team 07  |  December 18, 2026');c.drawRightString(192*mm,10*mm,str(doc.page))

SimpleDocTemplate('report.pdf',pagesize=A4,topMargin=14*mm,bottomMargin=19*mm,leftMargin=18*mm,rightMargin=18*mm,title='Team 07 | Distributed job runner',author='Team 07').build(S,onFirstPage=footer,onLaterPages=footer)
