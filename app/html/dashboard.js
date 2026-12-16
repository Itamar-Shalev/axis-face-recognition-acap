'use strict';

// UI preferences stay in this browser. No analytics, images, names or tokens
// are persisted by this module. A report is exported only on explicit demand.
(() => {
  const root = document.documentElement;
  const get = (key) => {
    try { return localStorage.getItem('face-lab.' + key); }
    catch { return null; }
  };
  const set = (key, value) => {
    try { localStorage.setItem('face-lab.' + key, value); return true; }
    catch { return false; }
  };
  const override = new URL(location.href).searchParams.get('lang');
  const locale = ['en', 'he'].includes(override) ? override : get('language');
  const hebrew = locale ? locale === 'he' : /^he\b/i.test(navigator.language);
  root.lang = hebrew ? 'he' : 'en';
  root.dir = hebrew ? 'rtl' : 'ltr';
  const t = window.labText = (en, he) => hebrew && he ? he : en;
  // Session-scoped visual privacy. This deliberately does not alter capture
  // policy on the device or revoke the signed-in viewer's access to the API.
  try { root.classList.toggle('private-mode', sessionStorage.getItem('face-lab.private') === 'true'); }
  catch { /* Storage is optional on embedded camera pages. */ }

  const labels = new Map(Object.entries({
    'Video speed': 'קצב וידאו', 'Waiting for video': 'בהמתנה לווידאו',
    'Pixel conversion': 'המרת פיקסלים', 'VDO copy in parallel': 'העתקת VDO במקביל',
    'Source preparation': 'הכנת תמונת המקור', 'Time per frame at target FPS': 'זמן לתמונה בקצב היעד',
    'Rejected for low focus': 'נפסלו עקב מיקוד נמוך',
    'Source preparation measures pixel conversion separately. VDO copies run in parallel. Compare the total frame time with the time available at the target rate.': 'זמן הכנת תמונת המקור נמדד בנפרד וכולל את המרת הפיקסלים. העתקת VDO מתבצעת במקביל. השוו את זמן העיבוד הכולל לזמן הזמין לתמונה בקצב היעד.',
    'Application navigation': 'ניווט באפליקציה', 'Skip to content': 'דילוג לתוכן',
    'Sections': 'עמודים', 'Live overview': 'שידור חי', 'Face captures': 'תמונות פנים',
    'People': 'אנשים', 'Registered people': 'אנשים רשומים', 'Events': 'אירועים',
    'Settings': 'הגדרות', 'Diagnostics': 'אבחון', 'CONNECTED DEVICE': 'מצלמה מחוברת',
    'Camera performance': 'ביצועי המצלמה', 'AXIS camera': 'מצלמת AXIS',
    'Faces processed on this device': 'עיבוד הפנים נעשה במצלמה',
    'Waiting for application…': 'בהמתנה לאפליקציה…',
    'ON-CAMERA FACE ANALYTICS': 'ניתוח פנים במצלמה', 'Connecting': 'מתחבר',
    'Connected': 'מחובר', 'Disconnected': 'מנותק', 'Awaiting first update': 'בהמתנה לעדכון ראשון',
    'Application unavailable': 'האפליקציה אינה זמינה', 'Application notice': 'הודעת אפליקציה',
    'Make sure Face Recognition Lab is running in the camera’s Apps page.': 'יש לוודא שהאפליקציה פועלת בעמוד היישומים במצלמה.',
    'Reconnect': 'חיבור מחדש', 'Privacy': 'פרטיות', 'Private display': 'תצוגה פרטית',
    'Hide personal data': 'הסתרת מידע אישי',
    'Video, names, history and settings are hidden in this tab. Camera processing, storage and event delivery continue.': 'הווידאו, השמות, ההיסטוריה וההגדרות מוסתרים בכרטיסייה זו. העיבוד, השמירה ושליחת האירועים במצלמה נמשכים.',
    'Faces in frame': 'פנים בתמונה', 'detected': 'אותרו', 'Awaiting camera frames': 'בהמתנה לתמונה מהמצלמה',
    'Known faces': 'פנים מוכרות', 'matched': 'זוהו', 'Above matching threshold': 'מעל סף ההתאמה',
    'Unrecognized': 'ללא זיהוי', 'faces': 'פנים', 'No accepted match': 'אין התאמה מאושרת',
    'Analysis speed': 'קצב ניתוח', 'Measured on the device': 'נמדד במצלמה',
    'Analysis processors': 'מעבדי ניתוח', 'Face detection': 'איתור פנים', 'Identity comparison': 'השוואת זהות',
    'Awaiting processor status': 'ממתין לנתוני המעבד', 'Waiting for status': 'ממתין לנתונים',
    'Processing settings': 'הגדרות עיבוד', 'Live camera': 'וידאו חי', 'Pause preview': 'השהיית תצוגה',
    'WAITING': 'ממתין', 'LIVE': 'שידור חי', 'PAUSED': 'מושהה', 'View': 'תצוגה',
    'Smooth camera video': 'וידאו רציף מהמצלמה', 'Compatibility video (MJPEG)': 'מצב תאימות (MJPEG)',
    'Analyzed frames + boxes': 'תמונות שנותחו עם מסגרות', 'Video quality': 'איכות וידאו',
    'Detecting resolutions…': 'בודק רזולוציות…', 'Reconnect video': 'חיבור וידאו מחדש',
    'Live camera video': 'שידור חי מהמצלמה', 'Current camera frame': 'תמונה נוכחית מהמצלמה',
    'Connecting to camera': 'מתחבר למצלמה', 'Opening the camera’s live video stream.': 'פותח את השידור החי מהמצלמה.',
    'Waiting for video measurements.': 'ממתין לנתוני הווידאו.',
    'Smooth video and recognition update independently. Select Analyzed frames + boxes to inspect the exact frame behind a recognition result.': 'הווידאו והזיהוי מתעדכנים בנפרד. כדי לראות את התמונה שממנה התקבלה תוצאת זיהוי, יש לבחור בתמונות שנותחו עם מסגרות.',
    'Known': 'מוכר', 'Unknown': 'לא מוכר', 'Quality check': 'בדיקת איכות',
    'No analysis received': 'טרם התקבלו תוצאות', 'Latest analyzed face results': 'תוצאות ניתוח אחרונות',
    'Recent captures': 'תמונות אחרונות', 'View all': 'הצגת הכול', 'No captures yet': 'טרם נשמרו תמונות',
    'Qualifying faces appear here as the camera sees them.': 'תמונות שעברו את בדיקות האיכות יופיעו כאן.',
    'Read the scores correctly.': 'איך לקרוא את הציונים?',
    'Detection is the face detector’s score. Similarity compares a face with saved references. A score shown as a percentage is not a probability that an identity is correct.': 'ציון האיתור מתייחס לנוכחות פנים בתמונה. ציון הדמיון משווה אותן לתמונות הייחוס. הציונים באחוזים אינם הסתברות שהזיהוי נכון.',
    'Faces seen by this camera': 'פנים שנקלטו במצלמה',
    'Review a capture and register it as a new person, or add it to someone’s references.': 'אפשר לבדוק תמונה ולרשום אדם חדש או להוסיף אותה לתמונות הייחוס של אדם קיים.',
    'Clear history': 'מחיקת היסטוריה', 'All faces': 'כל הפנים', 'Filter captures': 'סינון תמונות',
    'Retention is managed on the camera': 'תקופת השמירה מנוהלת במצלמה',
    'Choose references belonging to the same person.': 'יש לבחור תמונות ייחוס של אותו אדם.',
    'Register selected': 'רישום הבחירה', 'Clear selection': 'ניקוי בחירה',
    'Your capture gallery is empty': 'הגלריה ריקה',
    'Keep the application running and move into the camera’s view. Captures must pass the configured quality checks.': 'תמונות יופיעו לאחר שאדם ייכנס לשדה הראייה ויעבור את בדיקות האיכות.',
    'Your local face gallery': 'מאגר הפנים המקומי',
    'Manage reference photos and organize people into groups that you name.': 'ניהול תמונות ייחוס וחלוקה לקבוצות.',
    'Manage groups': 'ניהול קבוצות', 'Register from a capture': 'רישום מתמונה',
    'Search people': 'חיפוש אנשים', 'Search registered people': 'חיפוש אנשים רשומים',
    'Group': 'קבוצה', 'Filter people by group': 'סינון לפי קבוצה', 'All groups': 'כל הקבוצות', 'Ungrouped': 'ללא קבוצה',
    'No gallery loaded': 'המאגר לא נטען', 'Export gallery': 'ייצוא מאגר', 'Import gallery': 'ייבוא מאגר',
    'No one registered yet': 'אין אנשים רשומים',
    'Select a face in Face captures, give it a name, and save it to this camera’s gallery.': 'אפשר לבחור תמונה, לתת לה שם ולשמור אותה במאגר המצלמה.',
    'Open face captures': 'מעבר לתמונות', 'Recognition events': 'אירועי זיהוי',
    'Inspect identity decisions and delivery to configured integrations.': 'בדיקת תוצאות הזיהוי ומשלוח האירועים למערכות המחוברות.',
    'Export CSV': 'ייצוא CSV', 'AXIS events': 'אירועי AXIS', 'Awaiting status': 'בהמתנה לעדכון',
    'Event history': 'היסטוריית אירועים', 'Awaiting events': 'בהמתנה לאירועים', 'Time': 'שעה', 'Event': 'אירוע',
    'Person': 'אדם', 'Similarity': 'דמיון', 'Delivery': 'מסירה', 'Capture': 'תמונה',
    'No recognition events yet.': 'טרם התקבלו אירועי זיהוי.',
    'Delivery reports AXIS event-service acceptance and webhook HTTP responses. MQTT broker delivery is monitored in the camera’s MQTT settings. An identity event is a model decision under the current settings.': 'נתוני המסירה מציגים קבלה בשירות האירועים של AXIS ותגובות HTTP מהיעד. מסירה לשרת MQTT נבדקת בהגדרות המצלמה. כל אירוע זיהוי מבוסס על החלטת המודל לפי ההגדרות הנוכחיות.',
    'Measurements from the running application. Charts cover the last minute while this tab is open.': 'מדידות מהאפליקציה הפעילה במצלמה. התרשימים מציגים את הדקה האחרונה שבה הכרטיסייה פתוחה.',
    'Target FPS': 'קצב יעד', 'Frame processing time': 'זמן עיבוד לתמונה', 'Latest DLPU job': 'פעולת DLPU אחרונה',
    'Process CPU': 'שימוש האפליקציה במעבד', 'Resident memory': 'זיכרון בשימוש',
    'Each chart scales independently from zero. CPU usage of 100% equals one core. Gaps indicate missing samples.': 'לכל תרשים קנה מידה משלו החל מאפס. שימוש של 100% במעבד שווה לליבה אחת. רווחים בתרשים מציינים מדידות חסרות.',
    'Performance benchmark': 'בדיקת ביצועים', 'Test duration': 'משך הבדיקה', 'Start test': 'התחלת בדיקה',
    'Export JSON': 'ייצוא JSON',
    'Tests use the current scene and settings. Keep this tab visible. FPS is calculated from processed frame counts. Timings are sampled at each status update.': 'הבדיקה מתבצעת בתנאי הצילום ובהגדרות הנוכחיות. יש להשאיר כרטיסייה זו פעילה. קצב הניתוח מחושב לפי מספר התמונות שעובדו. זמני העיבוד נדגמים בכל עדכון.',
    'Waiting for analysis': 'בהמתנה לניתוח', 'Analyzed frames': 'תמונות שנותחו', 'Average FPS': 'קצב ממוצע',
    'Median time': 'זמן חציוני', '95th percentile': 'אחוזון 95', 'Image source': 'מקור התמונה',
    'Requested resolution': 'רזולוציה מבוקשת', 'Actual VDO source': 'רזולוציית VDO בפועל', 'Analysis preview': 'תצוגת הניתוח',
    'Profile': 'פרופיל', 'Extra tiles': 'מקטעים נוספים', 'Skipped frames': 'תמונות שדולגו',
    'Processing stages': 'שלבי העיבוד', 'Detector': 'מנוע איתור פנים', 'Quality and comparison': 'איכות והשוואה',
    'Preview encoding': 'קידוד תצוגה', 'CPU threads': 'תהליכוני מעבד', 'Application activity': 'פעילות האפליקציה',
    'Uptime': 'זמן פעילות', 'Failed quality checks': 'כישלונות בבדיקות איכות', 'Duplicates suppressed': 'כפילויות שסוננו',
    'Stored captures': 'תמונות שנשמרו', 'Storage used': 'נפח אחסון בשימוש',
    'Application settings': 'הגדרות האפליקציה', 'Configure this camera': 'הגדרת המצלמה',
    'Changes are saved on the device. Review recognition and delivery behavior after adjusting settings.': 'השינויים נשמרים במצלמה. לאחר העדכון מומלץ לבדוק את תוצאות הזיהוי ומשלוח האירועים.',
    'Unsaved changes': 'שינויים שלא נשמרו', 'Processing performance': 'ביצועי עיבוד',
    'Control analysis independently of the live camera video. Requested analysis FPS is a ceiling; measured throughput depends on the scene and other camera applications.': 'קצב הניתוח נפרד מהווידאו החי. הקצב המבוקש הוא הגבול העליון. הביצועים בפועל תלויים בתמונה וביישומים האחרים במצלמה.',
    'Current processing backends': 'מנועי עיבוד פעילים', 'Current processors': 'מעבדים פעילים',
    'DLPU model preparation': 'זמן הכנת מודל DLPU', 'Not measured': 'טרם נמדד', 'Detector model': 'מודל איתור',
    'No DLPU model reported': 'אין מידע על מודל DLPU', 'Waiting for processing measurements.': 'בהמתנה למדידות ביצועים.',
    'DLPU acceleration applies to face detection. Identity comparison uses SFace on the CPU, preserving compatibility with registered people. The processor status above reports what is actually running.': 'האצת DLPU משמשת לאיתור פנים. השוואת הזהות מתבצעת עם SFace במעבד לשמירת התאימות למאגר. למעלה מוצג מצב המעבדים בפועל.',
    'Recognition': 'זיהוי פנים', 'Control which faces qualify and when an identity is accepted.': 'קביעת תנאי האיכות והספים לקבלת זיהוי.',
    'Capture quality': 'איכות התמונה',
    'The camera compares a short burst of qualifying images and favors faces with clear detail. Raising the focus threshold can reduce blurred captures, but may also leave fewer photos in low light. Existing photos stay in history.': 'המצלמה משווה רצף קצר של תמונות שעברו את בדיקות האיכות ומעדיפה תמונות שבהן פרטי הפנים ברורים. העלאת סף המיקוד עשויה לצמצם את הטשטוש וגם להפחית את מספר התמונות שיישמרו בתאורה חלשה. תמונות קודמות נשארות בהיסטוריה.',
    'Capture history': 'היסטוריית תמונות', 'Bound the history kept on the camera. Registered references are managed separately.': 'קביעת מגבלות השמירה במצלמה. תמונות ייחוס מנוהלות בנפרד.',
    'Events & integrations': 'אירועים וחיבורים', 'Publish recognition decisions to camera rules and your own systems.': 'שליחת תוצאות הזיהוי לכללי המצלמה ולמערכות חיצוניות.',
    'Discard changes': 'ביטול שינויים', 'Save settings': 'שמירת הגדרות',
    'Local gallery · Camera authentication · No cloud inference': 'מאגר מקומי · כניסה דרך המצלמה · עיבוד מקומי',
    'FACE GALLERY': 'מאגר הפנים', 'Register this face': 'רישום פנים', 'Close enrollment': 'סגירת הרישום',
    'Selected face capture': 'תמונה שנבחרה', 'Confirm who this face belongs to. Only save a clear, correct reference.': 'יש לוודא את זהות האדם ולשמור רק תמונת ייחוס ברורה ונכונה.',
    'Save as': 'שמירה בתור', 'A new person': 'אדם חדש', 'A reference for an existing person': 'תמונת ייחוס לאדם רשום',
    'Person’s name': 'שם האדם', 'e.g. Itamar': 'לדוגמה, איתמר', 'This name will appear in recognition results and events.': 'השם יופיע בתוצאות הזיהוי ובאירועים.',
    'Registered person': 'אדם רשום', 'Cancel': 'ביטול', 'Save reference': 'שמירת תמונת ייחוס',
    'REGISTERED PERSON': 'אדם רשום', 'Manage person': 'ניהול פרופיל', 'Close person details': 'סגירת פרטי אדם', 'Profile photo': 'תמונת פרופיל',
    'Display name': 'שם לתצוגה', 'Groups': 'קבוצות', 'Create or manage groups': 'יצירה וניהול קבוצות',
    'Reference photos': 'תמונות ייחוס', 'Each reference helps the camera compare future observations. Photos stay with this person.': 'תמונות הייחוס משמשות להשוואה בזיהויים הבאים ושייכות לפרופיל זה.',
    'Add photo': 'הוספת תמונה', 'Photo selected for this person': 'תמונה שנבחרה לפרופיל', 'Preparing photo…': 'מכין תמונה…',
    'Use a sharp photo of one person with the whole face visible. The camera checks it before adding a recognition reference.': 'יש לבחור תמונה חדה של אדם אחד שכל פניו גלויים. המצלמה תבדוק אותה לפני ההוספה.',
    'Add as reference': 'הוספה כתמונת ייחוס', 'Delete person': 'מחיקת אדם', 'Done': 'סיום', 'Save profile': 'שמירת פרופיל',
    'PEOPLE ORGANIZATION': 'ניהול אנשים', 'Close groups': 'סגירת קבוצות',
    'Create labels such as Employees, Authorized, or Suspects. A person can belong to more than one group. Assign membership in their profile.': 'אפשר ליצור קבוצות כמו עובדים ואורחים. ניתן לשייך אדם לכמה קבוצות דרך הפרופיל שלו.',
    'New group name': 'שם קבוצה חדשה', 'e.g. Employees': 'לדוגמה, עובדים', 'Create group': 'יצירת קבוצה', 'Cancel edit': 'ביטול עריכה',
    'Confirm action': 'אישור פעולה', 'Cancel confirmation': 'ביטול אישור', 'Confirm': 'אישור',
    'DLPU active': 'DLPU פעיל', 'Preparing DLPU': 'מכין DLPU', 'CPU fallback': 'מעבר למעבד',
    'DLPU unavailable': 'DLPU אינו זמין', 'CPU analysis': 'ניתוח במעבד', 'Analysis paused': 'הניתוח מושהה',
    'Auto · DLPU with CPU fallback': 'אוטומטי · DLPU עם גיבוי מעבד', 'DLPU required': 'נדרש DLPU',
    'Webhook bearer token': 'אסימון אימות ל־Webhook', 'Leave blank to keep the current token': 'להשאיר ריק לשמירת האסימון הקיים',
    'Remove the saved webhook token when saving settings': 'מחיקת אסימון ה־Webhook בעת שמירת ההגדרות',
    'No token status received.': 'טרם התקבל מצב האסימון.',
    'No captures match this filter': 'אין תמונות התואמות לסינון', 'Try clearing some filters or change the date range.': 'אפשר להסיר מסננים או לשנות את טווח התאריכים.',
    'Captures appear after a face passes the configured checks.': 'תמונות יוצגו לאחר שיעברו את בדיקות האיכות.',
    'Register a clear face from Face captures to create your first person.': 'כדי ליצור פרופיל ראשון יש לבחור תמונה ברורה מתוך תמונות הפנים.',
    'No matching people': 'לא נמצאו אנשים', 'Try another name or group.': 'נסו לחפש לפי שם או קבוצה אחרים.',
    'Manage': 'ניהול', 'Stored on this camera': 'שמור במצלמה',
    'Known person': 'אדם מוכר', 'Unknown face': 'פנים לא מוכרות', 'Integration test': 'בדיקת חיבור',
    'Ready': 'מוכן', 'Not ready': 'לא מוכן', 'Enabled': 'פעיל', 'Disabled': 'כבוי',
    'Checking…': 'בודק…', 'Client inactive': 'הלקוח אינו פעיל', 'Camera connected': 'המצלמה מחוברת',
    'Camera-managed event publisher': 'פרסום אירועים דרך המצלמה', 'Not verified here': 'טרם אומת',
    'Message receipt at your MQTT receiver is not verified here.': 'יש לבדוק את קבלת ההודעות בצד המקבל.',
    'Send AXIS test event': 'שליחת אירוע בדיקה ל־AXIS', 'Send webhook test event': 'שליחת אירוע בדיקה ל־Webhook',
    'MQTT through the camera': 'פרסום MQTT דרך המצלמה',
    'Enable AXIS events above, then connect the camera’s MQTT client to your broker and add this application’s event topic filter:': 'יש להפעיל אירועי AXIS, לחבר את לקוח ה־MQTT במצלמה לשרת ולהוסיף את מסנן האירועים של האפליקציה.',
    'Checking MQTT…': 'בודק MQTT…', 'Check MQTT status': 'בדיקת מצב MQTT',
    'Face Lab publishing configured': 'פרסום אירועי האפליקציה הוגדר', 'Enable Face Lab publishing': 'הפעלת פרסום אירועי האפליקציה',
    'Open camera settings': 'פתיחת הגדרות המצלמה',
    'In the camera interface, open System → MQTT. AXIS event rules are configured under System → Events → Rules.': 'בממשק המצלמה יש לבחור MQTT תחת System. הגדרת כללים נמצאת ב־Rules תחת System ו־Events.',
    'This is an AXIS event-filter expression. The final broker topic depends on the camera’s MQTT publisher configuration. Check MQTT status reads the native camera API; enabling publication adds only this filter and preserves the existing options. Broker credentials remain in the camera interface.': 'הנושא בשרת נקבע לפי הגדרת הפרסום במצלמה. בדיקת המצב קוראת את הנתונים מהמצלמה. הפעלת הפרסום מוסיפה את המסנן הזה ושומרת את ההגדרות הקיימות. פרטי ההתחברות לשרת נשארים בממשק המצלמה.'
  }));

  // Translate only trusted interface labels. Names, zone labels, notes, IDs,
  // endpoint URLs and server-provided messages must always remain verbatim.
  const settingLabels = {
    detector_backend: ['מעבד לאיתור פנים', 'מצב אוטומטי מנסה תחילה את מאיץ ARTPEC-9. אם הוא אינו זמין, האיתור עובר למעבד. בחירה בדרישת DLPU תשהה את הניתוח כאשר המאיץ לא זמין. השוואת הזהות פועלת במעבד.'],
    analysis_fps: ['קצב ניתוח מבוקש', 'מספר התמונות המרבי לניתוח בשנייה. הקצב הנמדד מוצג בשידור החי.'],
    cpu_threads: ['תהליכוני מעבד', 'הגבלה לפי מספר הליבות הזמינות במצלמה. גם יישומים אחרים משתמשים במשאבים אלו.'],
    detector_width: ['גודל הקלט לאיתור במעבד', 'אורך הצלע הארוכה בפיקסלים. קלט קטן עלול להחמיץ פנים מרוחקות. קלט המאיץ קבוע בגודל 640 × 384.'],
    max_identity_faces: ['השוואות זהות בכל תמונה', 'מספר הפנים המרבי שיועבר להשוואה בכל תמונה. הגדלת המספר מוסיפה זמן עיבוד.'],
    detection_threshold: ['סף איתור פנים', 'ציון בין 0 ל־1. רק תוצאות שעוברות את הסף ימשיכו לבדיקה.'],
    match_threshold: ['סף דמיון', 'דמיון קוסינוס מינימלי לאישור זהות. ערך 0.50 מוצג כדמיון של 50%.'],
    match_margin: ['הפרש מהמועמד הבא', 'הפער המינימלי בין שני ציוני ההתאמה הגבוהים ביותר.'],
    confirm_frames: ['מספר תצפיות לאישור', 'מספר התצפיות הנדרשות לפני אישור הזהות.'],
    min_face_pixels: ['גודל פנים מזערי', 'גודל פנים בפיקסלים בתמונת המקור. פנים קטנות מכילות פחות פרטים.'],
    min_eye_distance: ['מרחק מזערי בין העיניים', 'מרחק בפיקסלים בין העיניים שזוהו בתמונה.'],
    min_blur: ['חדות מזערית', 'שונות לפלסיאן של פני אדם בתמונה בגודל 128 פיקסלים בגווני אפור. ציון גבוה מצביע על חדות גבוהה.'],
    capture_min_detection_score: ['ציון איתור לשמירה', 'סף האיתור לשמירת תמונה בהיסטוריה. התמונה צריכה לעבור גם את בדיקות האיכות.'],
    capture_min_face_pixels: ['גודל פנים לשמירה', 'גודל מזערי בפיקסלים לשמירת התמונה. פנים גדולות יותר שומרות על פרטים רבים יותר.'],
    capture_min_eye_distance: ['מרחק עיניים לשמירה', 'מרחק מזערי בפיקסלים בין העיניים. מסייע בסינון פנים רחוקות או מוטות.'],
    capture_min_sharpness: ['חדות לשמירה', 'סף חדות לשמירה בהיסטוריה. העלאת הערך תסנן תמונות מטושטשות יותר.'],
    capture_min_focus: ['סף מיקוד לשמירה', 'ציון המיקוד נע בין 0 ל־100 ומתחשב ברעש בתמונה. מומלץ להתחיל ב־55. העלו את הסף לסינון תמונות מטושטשות יותר או בחרו 0 לכיבוי מסנן זה.'],
    capture_confirm_frames: ['תמונות ברורות לפני שמירה', 'המצלמה מעדיפה את התמונה החדה ביותר ברצף. ככל שהמספר גבוה יותר, הפנים צריכות להישאר גלויות זמן רב יותר.'],
    capture_duplicate_seconds: ['השהיה בין תמונות דומות', 'זמן מזערי בשניות בין שמירות של תמונות דומות. ערך 0 מבטל את הסינון הנוסף.'],
    capture_interval_seconds: ['מרווח שמירה במסלול מעקב', 'זמן מזערי בשניות בין שמירות של אותו אדם במהלך המעקב.'],
    retention_days: ['משך שמירת ההיסטוריה', 'גיל מרבי בימים. תמונות ישנות עשויות להימחק מוקדם יותר כאשר מגיעים למגבלת האחסון.'],
    max_captures: ['כמות תמונות מרבית', 'התמונות הישנות ביותר יימחקו ראשונות.'],
    max_storage_mb: ['מגבלת אחסון תמונות', 'נפח מוקצה ביחידות MiB. המצלמה משאירה מקום פנוי. תמונות ייחוס נשמרות בנפרד מההיסטוריה.'],
    event_cooldown_seconds: ['השהיה בין אירועים', 'זמן מזערי בשניות בין אירועי זיהוי חוזרים.'],
    axis_events_enabled: ['פרסום אירועי AXIS', 'מאפשר שימוש באירועי האפליקציה בכללי המצלמה ובפרסום MQTT דרך המצלמה.'],
    webhook_enabled: ['שליחה ל־Webhook', 'שליחת פרטי אירוע בפורמט JSON ליעד שהוגדר. מומלץ להשתמש ב־HTTPS.'],
    webhook_url: ['כתובת Webhook', 'כתובת השירות שיקבל את אירועי הזיהוי.']
  };

  function translateLabels(element) {
    for (const node of element.childNodes) {
      if (node.nodeType !== Node.TEXT_NODE) continue;
      const original = node.nodeValue.trim();
      const translation = labels.get(original);
      if (translation) node.nodeValue = node.nodeValue.replace(original, translation);
    }
  }

  function translateStatic() {
    for (const element of document.body.querySelectorAll('*:not(script):not(style)')) {
      translateLabels(element);
      for (const attribute of ['title', 'placeholder', 'alt', 'aria-label']) {
        const value = labels.get(element.getAttribute(attribute));
        if (value) element.setAttribute(attribute, value);
      }
    }
  }

  function explicitTranslation(element) {
    const text = element.dataset.he;
    if (!text) return;
    const target = [...element.childNodes].find((child) => child.nodeType === Node.TEXT_NODE && child.textContent.trim());
    if (target && target.textContent !== text) target.textContent = text;
  }

  function translateAdded(element) {
    if (element.dataset.he) explicitTranslation(element);
    const fixed = '.empty-state h3, .empty-state p, .ungrouped-label, .person-card-bottom button, ' +
      '.table-empty, .event-type, .integration-heading strong, .integration-label, .integration-card > p, ' +
      '.integration-card:last-child > small, .integration-test-buttons button, .mqtt-help > :is(h3,p,small,a), ' +
      '#people-group-filter option:is([value=""],[value=ungrouped])';
    if (element.matches(fixed)) translateLabels(element);
    element.querySelectorAll(fixed).forEach(translateLabels);
    element.querySelectorAll('[data-he]').forEach(explicitTranslation);
    for (const field of element.querySelectorAll('.integration-card > p')) {
      if (/^(Accepted|Delivered) [0-9]/.test(field.textContent)) {
        field.textContent = field.textContent.replace(/^Accepted/, 'התקבלו').replace(/^Delivered/, 'נמסרו')
          .replace('Pending', 'ממתינים').replace('Failed', 'נכשלו').replace('Dropped', 'הושמטו');
      }
    }
  }

  function setupHebrew($) {
    const translateFields = () => {
      for (const [key, [title, description]] of Object.entries(settingLabels)) {
        const field = $('setting-' + key)?.closest('label');
        if (!field) continue;
        const label = field.querySelector('.checkbox-copy strong') || field.querySelector('span');
        if (label && !label.children.length) label.textContent = title;
        const help = field.querySelector('small');
        if (help) help.textContent = description;
      }
      const form = $('settings-form');
      form.querySelectorAll('label span, label small, option').forEach(translateLabels);
      const sizes = $('setting-capture_resolution');
      if (sizes) for (const option of sizes.options) {
        if (option.value !== 'auto') option.textContent = '\u2066' + option.textContent + '\u2069';
      }
      const token = $('setting-webhook_token');
      if (token && labels.has(token.placeholder)) token.placeholder = labels.get(token.placeholder);
    };
    // Set after app.js and optional extensions have registered their fields.
    queueMicrotask(translateFields);
    document.querySelectorAll('[data-he]').forEach(explicitTranslation);
    const observer = new MutationObserver((changes) => {
      for (const change of changes) {
        for (const node of change.addedNodes) {
          if (node.nodeType !== Node.ELEMENT_NODE) continue;
          translateAdded(node);
        }
      }
    });
    observer.observe(document.body, {childList:true, subtree:true});
    const connection = new MutationObserver(() => {
      translateLabels($('connection-status'));
      translateLabels($('connection-error-title'));
    });
    for (const id of ['connection-status', 'connection-error-title']) connection.observe($(id), {childList:true});
    document.addEventListener('facelab:view', () => {
      translateLabels($('page-title'));
      document.title = $('page-title').textContent + ' · Face Recognition Lab';
    });
    document.addEventListener('facelab:snapshot', ({detail:snapshot}) => {
      for (const id of ['acceleration-badge', 'live-acceleration-badge', 'acceleration-model',
        'acceleration-load-time', 'acceleration-job-time', 'stream-status', 'video-empty-title',
        'metric-inference', 'performance-summary']) translateLabels($(id));
      $('last-update').textContent = $('last-update').textContent.replace(/^Updated /, 'עודכן ');
      const format = (value) => new Intl.NumberFormat('he').format(value);
      const {camera = {}, status, settings, people, events} = snapshot;
      if (camera.width && camera.height) {
        const resolution = '\u2066' + camera.width + ' × ' + camera.height + '\u2069';
        $('metric-frame-detail').textContent = 'ניתוח ' + resolution;
        $('device-detail').textContent = $('live-detection-backend').textContent + ' · ' + resolution;
      }
      $('people-summary').textContent = format(people.length) + ' אנשים · ' +
        format(people.reduce((sum, person) => sum + (Number(person.templates) || 0), 0)) + ' תמונות ייחוס';
      $('event-count').textContent = format(events.length) + ' אירועים אחרונים · לפי שעון הדפדפן';
      const storage = $('capture-storage');
      storage.textContent = storage.textContent.replace(' captures', ' תמונות').replace('up to ', 'עד ').replace(' days', ' ימים');
      const policy = status.capture_policy;
      if (policy) $('capture-policy-summary').textContent = 'מתחילת ההפעלה נשמרו ' + format(policy.saved) +
        ' תמונות · ' + format(policy.quality_rejected) + ' תצפיות נפסלו בבדיקת האיכות' +
        (Number.isFinite(policy.focus_rejected) ? ' · ' + format(policy.focus_rejected) + ' נפסלו עקב מיקוד נמוך' : '') +
        ' · סוננו ' +
        format(policy.duplicates_suppressed) + ' כפילויות. ההיסטוריה הקודמת נשמרת.';
      if (settings.save_captures === false) $('capture-policy-summary').textContent = 'שמירת תמונות חדשות כבויה. ההיסטוריה הקודמת נשמרת.';
      $('metric-inference').textContent = $('metric-inference').textContent.replace(/ ms latest analysis$/, ' מ״ש בניתוח האחרון');
    });
  }

  function setupPreferences({$}) {
    const privacy = $('privacy-toggle');
    const language = $('language-toggle');
    if (hebrew) {
      language.lang = 'en';
      language.title = 'English';
      language.querySelector('span').textContent = 'English';
      setupHebrew($);
    }
    language.addEventListener('click', () => {
      const next = hebrew ? 'en' : 'he';
      const url = new URL(location.href);
      // A reload also refreshes localized dynamic content. The app's
      // beforeunload handler guards any uncommitted edits.
      if (set('language', next)) url.searchParams.delete('lang');
      else url.searchParams.set('lang', next);
      if (url.href === location.href) location.reload();
      else location.replace(url.href);
    });

    function updatePrivacy() {
      const hidden = root.classList.contains('private-mode');
      privacy.setAttribute('aria-pressed', String(hidden));
      privacy.title = hidden ? t('Show personal data', 'הצגת מידע אישי') : t('Hide personal data', 'הסתרת מידע אישי');
      privacy.setAttribute('aria-label', privacy.title);
    }
    updatePrivacy();
    privacy.addEventListener('click', () => {
      const hidden = root.classList.toggle('private-mode');
      try { sessionStorage.setItem('face-lab.private', String(hidden)); }
      catch { /* Session storage may be unavailable. */ }
      updatePrivacy();
      if (hidden) {
        document.querySelectorAll('dialog[open]').forEach((dialog) => dialog.close());
        $('toast-region').replaceChildren();
        if (document.fullscreenElement) document.exitFullscreen().catch(() => {});
      }
      document.dispatchEvent(new CustomEvent('facelab:privacy', {detail:hidden}));
    });
  }

  // BEGIN DIAGNOSTIC METRICS
  const metric = (value) => Number.isFinite(value) && value >= 0 ? value : null;
  const rounded = (value) => Math.round(value * 100) / 100;
  const size = (width, height) => Number.isInteger(width) && width > 0 && Number.isInteger(height) && height > 0 ? width + ' × ' + height : null;

  function sampleOf(snapshot, now) {
    const status = snapshot.status;
    const perf = status.performance || {}, accel = status.acceleration || {};
    const valid = status.running === true && !perf.motion_paused &&
      metric(status.frame_age_seconds) !== null && status.frame_age_seconds < 5;
    const measured = valid && perf.total_ms > 0;
    const hardware = accel.detector_backend === 'a9-dlpu-tflite' && accel.state === 'ready';
    return {
      now, valid, uptime:metric(status.uptime_s), sequence:metric(status.frame_seq),
      source:size(snapshot.camera?.width, snapshot.camera?.height),
      profile:perf.performance_profile || snapshot.settings?.performance_profile || null,
      backend:hardware ? 'a9-dlpu-tflite' : accel.detector_backend === 'a9-dlpu-tflite' ? null : accel.detector_backend || null,
      dlpu:hardware && valid ? metric(accel.inference_ms) : null,
      fps:valid ? metric(status.fps) : null,
      latency:measured ? metric(perf.total_ms) : null,
      detector:measured ? metric(perf.detector_ms) : null,
      comparison:measured ? metric(perf.recognition_ms) : null,
      encoding:measured && perf.preview_encoded !== false ? metric(perf.preview_ms) : null,
      previewEncoded:measured && typeof perf.preview_encoded === 'boolean' ? perf.preview_encoded : null,
      sparseNv12:measured && typeof perf.sparse_nv12 === 'boolean' ? perf.sparse_nv12 : null,
      sourceTime:measured ? metric(perf.source_ms) : null,
      copyTime:measured ? metric(perf.capture_copy_ms) : null,
      budget:measured && metric(perf.target_fps) > 0 ? 1000 / perf.target_fps : null,
      focusRejected:metric(status.capture_policy?.focus_rejected),
      cpu:metric(status.process_cpu_percent), rss:metric(status.process_rss_bytes),
      skipped:metric(perf.skipped_capture_frames)
    };
  }

  function summary(values) {
    const sorted = values.filter(Number.isFinite).sort((a, b) => a - b);
    if (!sorted.length) return null;
    const n = sorted.length;
    const median = (sorted[Math.floor((n - 1) / 2)] + sorted[Math.floor(n / 2)]) / 2;
    return {
      samples:n, min:rounded(sorted[0]), max:rounded(sorted[n - 1]),
      mean:rounded(sorted.reduce((sum, x) => sum + x, 0) / n),
      median:rounded(median), p95:rounded(sorted[Math.ceil(n * .95) - 1])
    };
  }

  function benchmarkReport(samples) {
    const first = samples[0], last = samples[samples.length - 1];
    const frames = last.sequence - first.sequence;
    const elapsed = last.uptime - first.uptime;
    if (!(frames > 0 && elapsed > 0)) return null;
    const distinct = samples.slice(1).filter((row, index) => row.sequence > samples[index].sequence);
    const timings = (field) => summary(distinct.map((row) => row[field]));
    const enabledCount = (field) => distinct.some((row) => typeof row[field] === 'boolean') ?
      distinct.filter((row) => row[field] === true).length : null;
    const latency = timings('latency');
    if (!latency) return null;
    return {
      schema:'face-lab/benchmark/1', duration_seconds:rounded(elapsed), processed_frames:frames,
      analysis_fps:rounded(frames / elapsed), source:last.source, profile:last.profile, backend:last.backend,
      skipped_frames:first.skipped !== null && last.skipped >= first.skipped && last.skipped !== null ? last.skipped - first.skipped : null,
      sampled_frame_ms:latency, detection_ms:timings('detector'), comparison_ms:timings('comparison'),
      source_ms:timings('sourceTime'), capture_copy_ms:timings('copyTime'), frame_budget_ms:timings('budget'),
      preview_ms:timings('encoding'), dlpu_job_ms:timings('dlpu'),
      preview_encoded_samples:enabledCount('previewEncoded'), sparse_nv12_samples:enabledCount('sparseNv12'),
      focus_rejected:first.focusRejected !== null && last.focusRejected !== null && last.focusRejected >= first.focusRejected ?
        last.focusRejected - first.focusRejected : null,
      process_cpu_percent:summary(samples.map((s) => s.cpu)), process_rss_bytes:summary(samples.map((s) => s.rss))
    };
  }

  function chartPath(samples, key) {
    const last = samples[samples.length - 1];
    if (!last) return '';
    const ceiling = Math.max(1, ...samples.map((p) => metric(p[key]) || 0));
    let path = '', previous = null;
    for (const sample of samples) {
      const value = metric(sample[key]);
      if (value === null) { previous = null; continue; }
      const x = 359 - (last.now - sample.now) / 60000 * 358;
      const y = 94 - value / ceiling * 92;
      const join = previous && sample.now - previous.now < 3500;
      path += (join ? 'L' : 'M') + rounded(x) + ' ' + rounded(y);
      if (!join) path += 'h0.01';
      previous = sample;
    }
    return path;
  }
  // END DIAGNOSTIC METRICS

  function setupDiagnostics({$, state, downloadBlob}) {
    const integer = new Intl.NumberFormat(root.lang, {maximumFractionDigits:0});
    const count = (value) => metric(value) === null ? null : integer.format(value);
    const unit = (value, suffix, precision = 1) => metric(value) === null ? null : value.toFixed(precision) + ' ' + suffix;
    const ms = (value) => unit(value, 'ms');
    const mib = (bytes) => metric(bytes) === null ? null : unit(bytes / (1024 * 1024), 'MiB');
    const put = (id, value) => { $(id).textContent = value ?? '—'; };
    const start = $('benchmark-start'), duration = $('benchmark-seconds');
    const progress = $('benchmark-progress'), status = $('benchmark-status');
    const save = $('benchmark-export'), output = $('benchmark-output');
    const chart = [];
    let test = null, report = null, latest = null, staleTimer, configKey = null;

    function freshness(label, css) {
      const badge = $('diag-freshness');
      badge.textContent = label;
      badge.className = 'acceleration-badge ' + css;
    }

    function paintChart() {
      if (state.view !== 'diagnostics') return;
      for (const [id, key] of [['fps', 'fps'], ['time', 'latency'], ['cpu', 'cpu']]) {
        $('diag-' + id + '-line').setAttribute('d', chartPath(chart, key));
      }
    }

    function draw(snapshot, sample) {
      const data = snapshot.status, p = data.performance || {}, counters = data.capture_policy || {};
      const active = sample.valid;
      const diag = (key, value) => put('diag-' + key, value);
      freshness(active ? t('Analyzing', 'ניתוח פעיל') : p.motion_paused ? t('Camera moving', 'מצלמה בתנועה') : t('Analysis paused', 'הניתוח מושהה'), active ? 'ready' : 'warning');
      diag('fps', unit(sample.fps, 'FPS'));
      diag('time', ms(sample.latency));
      diag('cpu', unit(sample.cpu, '%'));
      diag('target', count(p.target_fps || p.requested_fps));
      diag('job', ms(sample.dlpu));
      diag('memory', mib(sample.rss));
      diag('request', p.capture_request || snapshot.settings?.capture_resolution);
      diag('source', active ? sample.source : null);
      const idle = t('Idle · on demand', 'בהמתנה · לפי בקשה');
      diag('preview', sample.previewEncoded === false ? idle : active ? size(p.preview_width, p.preview_height) : null);
      diag('conversion', sample.sparseNv12 === null ? null : sample.sparseNv12 ?
        t('Selective NV12', 'המרת NV12 חלקית') : t('Full frame', 'תמונה מלאה'));
      diag('copy', ms(sample.copyTime));
      diag('source-ms', ms(sample.sourceTime));
      diag('budget', ms(sample.budget));
      $('diag-budget').classList.toggle('over-budget', sample.budget !== null && sample.latency > sample.budget);
      diag('profile', sample.profile);
      diag('tiles', active ? count(p.tile_passes) : null);
      diag('skipped', count(sample.skipped));
      diag('note', p.capture_note || '');
      $('diag-note').hidden = !p.capture_note;
      diag('detector', active ? $('detection-backend').textContent : null);
      diag('identity', active ? $('recognition-backend').textContent : null);
      diag('detection', ms(sample.detector));
      diag('comparison', ms(sample.comparison));
      diag('encoding', sample.previewEncoded === false ? idle : ms(sample.encoding));
      diag('threads', count(p.cpu_threads));
      diag('uptime', sample.uptime === null ? null : Math.floor(sample.uptime / 3600) + 'h ' + Math.floor(sample.uptime % 3600 / 60) + 'm ' + Math.floor(sample.uptime % 60) + 's');
      diag('frames', count(sample.sequence));
      diag('rejected', count(counters.quality_rejected));
      diag('focus-rejected', count(sample.focusRejected));
      diag('duplicates', count(counters.duplicates_suppressed));
      diag('stored', count(data.captures_count));
      diag('storage', metric(data.storage_bytes) !== null && metric(data.storage_limit_bytes) !== null
        ? mib(data.storage_bytes) + ' / ' + mib(data.storage_limit_bytes) : null);
      paintChart();
    }

    const canStart = () => state.connected && latest && latest.valid && latest.latency !== null &&
      latest.sequence !== null && latest.uptime !== null && performance.now() - latest.now < 5000 && !document.hidden;

    function stop(message) {
      test = null;
      start.textContent = t('Start test', 'התחלת בדיקה');
      start.disabled = !canStart();
      duration.disabled = false;
      progress.hidden = true;
      status.textContent = message;
      output.hidden = !report;
      save.disabled = !report;
    }

    function collect(sample, key) {
      const first = test.samples[0], previous = test.samples[test.samples.length - 1];
      if (!sample.valid || sample.uptime === null || sample.sequence === null || sample.sequence < previous.sequence ||
          sample.uptime < previous.uptime || sample.now - previous.now > 5000 || key !== test.key) {
        stop(t('Test interrupted. Check the camera and settings, then retry.', 'הבדיקה הופסקה. יש לבדוק את המצלמה וההגדרות ולנסות שוב.'));
        return;
      }
      test.samples.push(sample);
      const elapsed = sample.uptime - first.uptime;
      progress.value = Math.min(test.seconds, elapsed);
      if (elapsed < test.seconds) return;
      report = benchmarkReport(test.samples);
      if (!report) {
        stop(t('No new frames to measure.', 'אין תמונות חדשות למדידה.'));
        return;
      }
      put('benchmark-frames', count(report.processed_frames));
      put('benchmark-fps', report.analysis_fps.toFixed(2));
      put('benchmark-median', ms(report.sampled_frame_ms.median));
      put('benchmark-p95', ms(report.sampled_frame_ms.p95));
      stop(t('Completed', 'הבדיקה הושלמה') + ' · ' + report.duration_seconds + ' s · ' + report.sampled_frame_ms.samples +
        t(' timing samples', ' דגימות זמן') + ' · ' + [report.source, report.profile, report.backend].filter(Boolean).join(' · '));
    }

    start.addEventListener('click', () => {
      if (test) { stop(t('Test canceled.', 'הבדיקה בוטלה.')); return; }
      if (!canStart()) return;
      test = {samples:[latest], key:configKey, seconds:Number(duration.value)};
      report = null;
      start.textContent = t('Stop test', 'עצירת בדיקה');
      duration.disabled = true;
      progress.value = 0; progress.max = test.seconds;
      progress.hidden = false;
      status.textContent = t('Recording measurements…', 'אוסף מדידות…');
      output.hidden = true;
      save.disabled = true;
    });

    save.addEventListener('click', () => {
      if (report) downloadBlob(new Blob([JSON.stringify(report, null, 2) + '\n'], {type:'application/json'}), 'face-lab-benchmark.json');
    });

    document.addEventListener('visibilitychange', () => {
      if (document.hidden && test) stop(t('Test interrupted. Keep this tab visible.', 'הבדיקה הופסקה. יש להשאיר את הכרטיסייה גלויה.'));
    });
    document.addEventListener('facelab:view', paintChart);

    document.addEventListener('facelab:snapshot', ({detail:snapshot}) => {
      const sample = sampleOf(snapshot, performance.now());
      const p = snapshot.status.performance || {};
      // Configuration changes or a camera restart invalidate a timed run.
      const key = JSON.stringify([sample.source, sample.profile, sample.backend, p.cpu_threads,
        p.requested_fps, p.detector_width, snapshot.settings?.tiling, snapshot.settings?.max_identity_faces,
        snapshot.settings?.crop_max_edge, snapshot.settings?.crop_jpeg_quality, snapshot.settings?.capture_min_focus,
        snapshot.settings?.capture_confirm_frames, snapshot.settings?.min_quality_score]);
      if (latest && (sample.sequence < latest.sequence || sample.uptime < latest.uptime)) chart.length = 0;
      // Camera uptime keeps chart spacing independent of transport jitter.
      const chartTime = sample.uptime === null ? sample.now : sample.uptime * 1000;
      chart.push({...sample, now:chartTime});
      while (chart.length > 180 || chartTime - chart[0].now > 60000) chart.shift();
      latest = sample;
      configKey = key;
      draw(snapshot, sample);
      if (test) collect(sample, key);
      else {
        start.disabled = !canStart();
        if (!status.dataset.initialized && !start.disabled) {
          status.dataset.initialized = 'true';
          status.textContent = t('Ready to test', 'מוכן לבדיקה');
        }
      }
      clearTimeout(staleTimer);
      staleTimer = setTimeout(() => {
        freshness(t('Data is stale', 'הנתונים אינם עדכניים'), 'warning');
        if (test) stop(t('No recent measurements. Test interrupted.', 'אין מדידות עדכניות. הבדיקה הופסקה.'));
        start.disabled = true;
      }, 5000);
    });
  }

  if (hebrew) translateStatic();
  window.initLabDashboard = (lab) => {
    setupPreferences(lab);
    setupDiagnostics(lab);
  };
})();
